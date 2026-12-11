// Simulated ESP32-S3 LEDC backend for drivelink-vdev.
// Mirrors servo_hal::detail::LedcPool: 8 channels and 4 frequency timers
// (50..333 Hz, 14-bit resolution). An open takes the channel and timer it
// names (D-87, D-70); channels naming one timer share it, reference-counted,
// at one frequency.
// writeDuty() and stop() use only lock-free atomics so they are safe under
// both the native real-time allocation guard and ThreadSanitizer.
#include "mod_servo/hardware.hpp"
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>

namespace mod_servo::hw {
namespace {

constexpr uint16_t kMinFreqHz = 50;
constexpr uint16_t kMaxFreqHz = 333;
constexpr uint8_t kNoGpio = 0xFF;
constexpr size_t kMaxChannels = 8;
constexpr size_t kMaxTimers = 4;

// Match ESP-IDF esp_err_t numeric values used by servo_hal / InitFailed arg0.
constexpr core_os::Err kErrInvalidArg = 0x102; // ESP_ERR_INVALID_ARG
constexpr core_os::Err kErrInvalidState = 0x103; // ESP_ERR_INVALID_STATE

static_assert(std::atomic<bool>::is_always_lock_free, "SimServoOutput requires lock-free atomic<bool>");
static_assert(std::atomic<uint32_t>::is_always_lock_free, "SimServoOutput requires lock-free atomic<uint32_t>");

struct ChannelSlot {
    bool in_use = false;
    uint8_t pwm_pin = kNoGpio;
    int timer_index = -1;
    std::atomic<bool> stopped{true};
    std::atomic<uint32_t> duty_ticks{0};
};

struct TimerSlot {
    bool in_use = false;
    uint16_t freq_hz = 0;
    size_t ref_count = 0;
};

struct SimPool {
    std::mutex mutex;
    std::array<ChannelSlot, kMaxChannels> channels{};
    std::array<TimerSlot, kMaxTimers> timers{};

    void releaseChannelLocked(size_t ch_idx)
    {
        if (ch_idx >= kMaxChannels) {
            return;
        }
        ChannelSlot &ch = channels[ch_idx];
        ch.stopped.store(true, std::memory_order_release);
        ch.duty_ticks.store(0, std::memory_order_release);
        if (!ch.in_use) {
            return;
        }
        if (ch.timer_index >= 0 && static_cast<size_t>(ch.timer_index) < kMaxTimers) {
            TimerSlot &tm = timers[static_cast<size_t>(ch.timer_index)];
            if (tm.in_use) {
                if (tm.ref_count > 1U) {
                    --tm.ref_count;
                } else {
                    tm.in_use = false;
                    tm.freq_hz = 0;
                    tm.ref_count = 0;
                }
            }
        }
        ch.in_use = false;
        ch.pwm_pin = kNoGpio;
        ch.timer_index = -1;
    }
};

SimPool &pool()
{
    static SimPool s_pool;
    return s_pool;
}

class SimServoOutput final : public ServoOutput {
public:
    explicit SimServoOutput(size_t index) : m_index(index), m_ch(pool().channels[index]) {}

    ~SimServoOutput() override
    {
        m_ch.stopped.store(true, std::memory_order_release);
        auto &p = pool();
        std::lock_guard<std::mutex> lock(p.mutex);
        p.releaseChannelLocked(m_index);
    }

    core_os::Err writeDuty(uint32_t duty_ticks) override
    {
        if (duty_ticks > kMaxDutyTicks) {
            return kErrInvalidArg;
        }
        m_ch.duty_ticks.store(duty_ticks, std::memory_order_release);
        m_ch.stopped.store(false, std::memory_order_release);
        return core_os::kOk;
    }

    core_os::Err stop() override
    {
        m_ch.stopped.store(true, std::memory_order_release);
        return core_os::kOk;
    }

    uint32_t resolutionBits() const override { return kDutyResolutionBits; }

private:
    size_t m_index;
    ChannelSlot &m_ch;
};

} // namespace

std::unique_ptr<ServoOutput> openServoPwm(uint8_t unit, uint8_t ledc_timer, uint8_t pwm_pin, uint16_t pwm_freq_hz,
                                          core_os::Err &err)
{
    if (pwm_pin == kNoGpio || pwm_freq_hz < kMinFreqHz || pwm_freq_hz > kMaxFreqHz || unit >= kMaxChannels ||
        ledc_timer >= kMaxTimers) {
        err = kErrInvalidArg;
        return nullptr;
    }

    auto &p = pool();
    std::lock_guard<std::mutex> lock(p.mutex);

    // Reject duplicate GPIO claims across active simulated channels.
    for (size_t i = 0; i < kMaxChannels; ++i) {
        if (p.channels[i].in_use && p.channels[i].pwm_pin == pwm_pin) {
            err = kErrInvalidArg;
            return nullptr;
        }
    }

    const size_t ch_idx = unit;
    const size_t tm_idx = ledc_timer;
    if (p.channels[ch_idx].in_use || (p.timers[tm_idx].in_use && p.timers[tm_idx].freq_hz != pwm_freq_hz)) {
        err = kErrInvalidState;
        return nullptr;
    }

    TimerSlot &tm = p.timers[tm_idx];
    tm.in_use = true;
    tm.freq_hz = pwm_freq_hz;
    ++tm.ref_count;

    ChannelSlot &ch = p.channels[ch_idx];
    ch.in_use = true;
    ch.pwm_pin = pwm_pin;
    ch.timer_index = static_cast<int>(tm_idx);
    ch.duty_ticks.store(0, std::memory_order_release);
    ch.stopped.store(true, std::memory_order_release); // created forced low

    err = core_os::kOk;
    return std::make_unique<SimServoOutput>(ch_idx);
}

} // namespace mod_servo::hw
