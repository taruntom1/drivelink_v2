#include "fake_servo_hw.hpp"
#include "mod_servo/hardware.hpp"
#include <mutex>

namespace fake_servo_hw {

std::array<Channel, kMaxChannels> channels;
std::array<Timer, kMaxTimers> timers;
size_t open_channel_count = 0;
size_t total_opens = 0;
core_os::Err fail_next_open = 0;

namespace {

std::mutex s_pool_mutex;

void releaseChannelLocked(size_t ch_idx)
{
    Channel &ch = channels[ch_idx];
    ch.stopped.store(true);
    if (ch.open.exchange(false)) {
        if (open_channel_count > 0) {
            --open_channel_count;
        }
        if (ch.timer_index >= 0 && static_cast<size_t>(ch.timer_index) < kMaxTimers) {
            Timer &tm = timers[static_cast<size_t>(ch.timer_index)];
            if (tm.ref_count > 0) {
                --tm.ref_count;
                if (tm.ref_count == 0) {
                    tm.in_use = false;
                    tm.freq_hz = 0;
                }
            }
        }
        ch.timer_index = -1;
    }
}

class FakeServoOutput final : public mod_servo::hw::ServoOutput {
public:
    explicit FakeServoOutput(size_t index) : m_index(index), m_ch(channels[index]) {}

    ~FakeServoOutput() override
    {
        std::lock_guard<std::mutex> lock(s_pool_mutex);
        releaseChannelLocked(m_index);
    }

    core_os::Err writeDuty(uint32_t duty_ticks) override
    {
        if (m_ch.fail_write.load()) {
            return kDriverError;
        }
        if (duty_ticks > mod_servo::hw::kMaxDutyTicks) {
            return kDriverError;
        }
        if (auto *hook = m_ch.during_write.exchange(nullptr)) {
            hook(m_ch.during_write_ctx.load());
        }
        m_ch.duty_ticks.store(duty_ticks);
        m_ch.stopped.store(false);
        ++m_ch.writes;
        return core_os::kOk;
    }

    core_os::Err stop() override
    {
        if (m_ch.fail_stop.load()) {
            return kDriverError;
        }
        m_ch.stopped.store(true);
        ++m_ch.stops;
        return core_os::kOk;
    }

    uint32_t resolutionBits() const override { return mod_servo::hw::kDutyResolutionBits; }

    void setFallback(uint32_t duty_ticks) override
    {
        m_ch.fallback_ticks.store(duty_ticks);
        m_ch.fallbacks.fetch_add(1U);
    }

    void poll() override { m_ch.polls.fetch_add(1U); }

private:
    size_t m_index;
    Channel &m_ch;
};

} // namespace

void reset()
{
    std::lock_guard<std::mutex> lock(s_pool_mutex);
    for (auto &ch : channels) {
        ch.pwm_pin = 0;
        ch.pwm_freq_hz = 0;
        ch.timer_index = -1;
        ch.open.store(false);
        ch.stopped.store(true);
        ch.duty_ticks.store(0);
        ch.writes.store(0);
        ch.stops.store(0);
        ch.fail_write.store(false);
        ch.fail_stop.store(false);
        ch.fallback_ticks.store(0);
        ch.fallbacks.store(0);
        ch.polls.store(0);
        ch.during_write.store(nullptr);
        ch.during_write_ctx.store(nullptr);
    }
    for (auto &tm : timers) {
        tm.in_use = false;
        tm.freq_hz = 0;
        tm.ref_count = 0;
    }
    open_channel_count = 0;
    total_opens = 0;
    fail_next_open = 0;
}

size_t activeTimerCount()
{
    std::lock_guard<std::mutex> lock(s_pool_mutex);
    size_t count = 0;
    for (const auto &tm : timers) {
        if (tm.in_use) {
            ++count;
        }
    }
    return count;
}

} // namespace fake_servo_hw

namespace mod_servo::hw {

std::unique_ptr<ServoOutput> openServoPwm(uint8_t pwm_pin, uint16_t pwm_freq_hz, core_os::Err &err)
{
    using namespace fake_servo_hw;
    std::lock_guard<std::mutex> lock(s_pool_mutex);

    err = fail_next_open;
    fail_next_open = 0;
    if (err != core_os::kOk) {
        return nullptr;
    }
    if (pwm_freq_hz == 0U) {
        err = kDriverError;
        return nullptr;
    }

    // 1. Find a free LEDC channel slot.
    size_t ch_idx = kMaxChannels;
    for (size_t i = 0; i < kMaxChannels; ++i) {
        if (!channels[i].open.load()) {
            ch_idx = i;
            break;
        }
    }
    if (ch_idx == kMaxChannels) {
        err = kErrNotFound;
        return nullptr;
    }

    // 2. Reuse an active timer at the same frequency, or allocate a free one.
    size_t tm_idx = kMaxTimers;
    for (size_t i = 0; i < kMaxTimers; ++i) {
        if (timers[i].in_use && timers[i].freq_hz == pwm_freq_hz) {
            tm_idx = i;
            break;
        }
    }
    if (tm_idx == kMaxTimers) {
        for (size_t i = 0; i < kMaxTimers; ++i) {
            if (!timers[i].in_use) {
                tm_idx = i;
                break;
            }
        }
    }
    if (tm_idx == kMaxTimers) {
        err = kErrNotFound;
        return nullptr;
    }

    Timer &tm = timers[tm_idx];
    tm.in_use = true;
    tm.freq_hz = pwm_freq_hz;
    ++tm.ref_count;

    Channel &ch = channels[ch_idx];
    ch.pwm_pin = pwm_pin;
    ch.pwm_freq_hz = pwm_freq_hz;
    ch.timer_index = static_cast<int>(tm_idx);
    ch.open.store(true);
    ch.stopped.store(true); // created forced low
    ch.duty_ticks.store(0);
    ch.writes.store(0);
    ch.stops.store(0);
    ch.fallback_ticks.store(0);
    ch.fallbacks.store(0);
    ch.fail_write.store(false);
    ch.fail_stop.store(false);
    ch.during_write = nullptr;
    ch.during_write_ctx = nullptr;
    ++open_channel_count;
    ++total_opens;

    err = core_os::kOk;
    return std::make_unique<FakeServoOutput>(ch_idx);
}

} // namespace mod_servo::hw
