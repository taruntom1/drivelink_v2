#include "mod_flysky_receiver/module.hpp"
#include "mod_flysky_receiver/receiver.hpp"
#include "core/gpio_policy.hpp"
#include "core/instance.hpp"
#include "core_os/atomics.hpp"
#include "core_os/clock.hpp"
#include "core_os/diag_sink.hpp"
#include "drivelink/protocol/gen/type_receiver_flysky.hpp"

#include <atomic>
#include <bit>

namespace mod_flysky_receiver {
namespace {
namespace defs = drivelink::protocol::defs;
namespace d = defs::receiver_flysky;
namespace codes = defs::diag::codes::receiver_flysky;

constexpr uint32_t kPinStage = 1;
constexpr uint32_t kClaimStage = 2;
constexpr uint32_t kUartStage = 3;
constexpr size_t kReadBudget = 256;

static_assert(core_os::lockFreeAtomic<uint32_t>());
std::atomic<uint32_t> receiver_claimed{0};

struct ChannelItems {
    uint16_t center;
    uint16_t below;
    uint16_t above;
    uint16_t raw;
    uint16_t normalized;
};

constexpr ChannelItems kChannelItems[]{
    {d::kCh1Center, d::kCh1BelowCenter, d::kCh1AboveCenter, d::kCh1Raw, d::kCh1Normalized},
    {d::kCh2Center, d::kCh2BelowCenter, d::kCh2AboveCenter, d::kCh2Raw, d::kCh2Normalized},
    {d::kCh3Center, d::kCh3BelowCenter, d::kCh3AboveCenter, d::kCh3Raw, d::kCh3Normalized},
    {d::kCh4Center, d::kCh4BelowCenter, d::kCh4AboveCenter, d::kCh4Raw, d::kCh4Normalized},
    {d::kCh5Center, d::kCh5BelowCenter, d::kCh5AboveCenter, d::kCh5Raw, d::kCh5Normalized},
    {d::kCh6Center, d::kCh6BelowCenter, d::kCh6AboveCenter, d::kCh6Raw, d::kCh6Normalized},
    {d::kCh7Center, d::kCh7BelowCenter, d::kCh7AboveCenter, d::kCh7Raw, d::kCh7Normalized},
    {d::kCh8Center, d::kCh8BelowCenter, d::kCh8AboveCenter, d::kCh8Raw, d::kCh8Normalized},
    {d::kCh9Center, d::kCh9BelowCenter, d::kCh9AboveCenter, d::kCh9Raw, d::kCh9Normalized},
    {d::kCh10Center, d::kCh10BelowCenter, d::kCh10AboveCenter, d::kCh10Raw, d::kCh10Normalized},
};
static_assert(std::size(kChannelItems) == kChannelCount);

struct SavedCalibration {
    uint16_t center = 0;
    uint16_t below = 0;
    uint16_t above = 0;

    Calibration endpoints() const
    {
        return {int32_t{center} - below, center, int32_t{center} + above};
    }
};

class FlySkyModule final : public core::Instance {
public:
    ~FlySkyModule() override
    {
        if (m_source) {
            m_source.reset();
            receiver_claimed.store(0, std::memory_order_release);
        }
    }

    bool start(core::InstanceContext &ctx) override
    {
        if (!ctx.bindParam(d::kUartPort, &m_port) ||
            !ctx.bindParam(d::kUartRxPin, &m_rx_pin) ||
            !ctx.bindParam(d::kTimeoutMs, &m_timeout_ms) ||
            !ctx.bindSignal(d::kSamplePresent, &m_present) ||
            !ctx.bindSignal(d::kSampleFresh, &m_fresh) ||
            !ctx.bindSignal(d::kSampleAgeUs, &m_age_us)) {
            return false;
        }
        for (size_t i = 0; i < kChannelCount; ++i) {
            const auto &items = kChannelItems[i];
            auto &settings = m_calibration[i];
            if (!ctx.bindParam(items.center, &settings.center) ||
                !ctx.bindParam(items.below, &settings.below) ||
                !ctx.bindParam(items.above, &settings.above) ||
                !ctx.bindSignal(items.raw, &m_raw[i]) ||
                !ctx.bindSignal(items.normalized, &m_normalized[i])) {
                return false;
            }
        }
        if (!(core::gpio_policy::kEsp32s3ModulePins & core::gpio_policy::gpioBit(m_rx_pin))) {
            ctx.fail(kPinStage, -1);
            return false;
        }
        uint32_t expected = 0;
        if (!receiver_claimed.compare_exchange_strong(expected, 1, std::memory_order_acquire)) {
            ctx.fail(kClaimStage, -1);
            return false;
        }
        core_os::Err err = core_os::kOk;
        m_source = openByteSource(m_port, m_rx_pin, err);
        if (!m_source) {
            receiver_claimed.store(0, std::memory_order_release);
            ctx.fail(kUartStage, err);
            return false;
        }
        m_instance = ctx.instanceId();
        return true;
    }

    void tick(const core::TickContext &tick) override
    {
        std::array<uint8_t, kReadBudget> bytes;
        const ReadResult rx = m_source->read(bytes);
        int64_t now_us = tick.now_us;
        if (rx.lost || rx.size > bytes.size()) {
            m_receiver.resetDecoder();
            core_os::countDiag(codes::kRxLost, 1, m_instance);
        } else if (rx.size != 0) {
            now_us = core_os::nowUs();
            for (size_t i = 0; i < kChannelCount; ++i) {
                m_receiver.setCalibration(i, m_calibration[i].endpoints());
            }
            if (m_receiver.ingest({bytes.data(), rx.size}, static_cast<uint64_t>(now_us))) {
                const Sample &sample = *m_receiver.sample();
                m_present = true;
                m_raw = sample.raw;
                m_normalized = sample.normalized;
            }
        }

        m_receiver.setTimeoutUs(uint64_t{m_timeout_ms} * 1000);
        m_fresh = m_receiver.freshness(static_cast<uint64_t>(now_us)) == Freshness::Fresh;
        if (m_present) {
            m_age_us = core::sampleAgeUs(now_us, static_cast<int64_t>(m_receiver.sample()->received_us));
        }
    }

    core::Status runAction(uint16_t id, const core::ActionArgs &in, core::ActionOut &out) override
    {
        if (id != d::kCalibrationSet) {
            return core::Status::fail(core::Result::InvalidArgument, core::Detail::UnknownRef);
        }
        const uint32_t channel = in.values[0];
        const int32_t minimum = std::bit_cast<int32_t>(in.values[1]);
        const int32_t center = std::bit_cast<int32_t>(in.values[2]);
        const int32_t maximum = std::bit_cast<int32_t>(in.values[3]);
        if (channel == 0 || channel > kChannelCount || center < 0 || minimum >= center || center >= maximum) {
            return core::Status::fail(core::Result::InvalidArgument, core::Detail::BadValue);
        }
        const auto &items = kChannelItems[channel - 1];
        // Core checks all three descriptor ranges before committing any of
        // these values. Widen before subtracting untrusted signed endpoints.
        out.params[0] = {items.center, static_cast<uint32_t>(center)};
        out.params[1] = {items.below, static_cast<uint32_t>(int64_t{center} - minimum)};
        out.params[2] = {items.above, static_cast<uint32_t>(int64_t{maximum} - center)};
        out.param_count = 3;
        return core::Status::success();
    }

private:
    Receiver m_receiver;
    std::unique_ptr<ByteSource> m_source;
    std::array<SavedCalibration, kChannelCount> m_calibration{};
    RawChannels m_raw{};
    std::array<float, kChannelCount> m_normalized{};
    uint32_t m_age_us = core::kInvalidAgeUs;
    uint16_t m_timeout_ms = 0;
    uint8_t m_port = 0;
    uint8_t m_rx_pin = defs::kNoGpio;
    uint8_t m_instance = 0;
    bool m_present = false;
    bool m_fresh = false;
};

core::Instance *make(const core::InstanceConfig &) { return new FlySkyModule; }
} // namespace

const core::ModuleType kType{d::kDesc, make};

} // namespace mod_flysky_receiver
