#include "mod_motor/modules.hpp"
#include "mod_motor/interfaces.hpp"
#include "mod_motor/hardware.hpp"
#include "mod_motor/shared_logic.hpp"
#include "velocity_estimator.hpp"
#include "core_os/diag_sink.hpp"
#include "drivelink/protocol/gen/type_feedback_quadrature.hpp"
#include <limits>

namespace mod_motor {
namespace {
namespace defs = drivelink::protocol::defs;
namespace d = defs::feedback_quadrature;
namespace codes = defs::diag::codes;
// feedback_quadrature.InitFailed arg0 stages (documented in diag_codes.yaml).
constexpr uint32_t kStartStagePins = 1;
constexpr uint32_t kStartStageDriver = 2;

/// The local type's hardware: GPIO pins on the PCNT backend.
std::unique_ptr<hw::QuadratureCounter> openLocal(core::InstanceContext &ctx, QuadratureHw &hw) {
    const bool bound = ctx.bindParam(d::kPinA, &hw.pin_a) && ctx.bindParam(d::kPinB, &hw.pin_b) &&
        ctx.bindParam(d::kPullup, &hw.pullup) && ctx.bindParam(d::kGlitchNs, &hw.glitch_ns) && ctx.bindParam(d::kUnit, &hw.unit);
    if (!bound) { return nullptr; }
    if (hw.pin_a == defs::kNoGpio || hw.pin_b == defs::kNoGpio || hw.unit == defs::kNoUnit) {
        ctx.fail(kStartStagePins, -1);
        return nullptr;
    }
    core_os::Err err = core_os::kOk;
    auto counter = hw::openQuadrature(hw.unit, hw.pin_a, hw.pin_b, hw.pullup, hw.glitch_ns, err);
    if (!counter) { ctx.fail(kStartStageDriver, err != core_os::kOk ? err : -1); }
    return counter;
}

/// A quadrature encoder feedback: the logic of feedback.quadrature, for any
/// type with its traits. The module never resets the count; arm transitions
/// only re-prime the velocity estimator.
class QuadratureLogic final : public Feedback {
public:
    explicit QuadratureLogic(const QuadratureTraits &traits) : m_traits(traits) {}

    bool start(core::InstanceContext &ctx) override {
        m_instance = ctx.instanceId();
        const bool bound = ctx.bindParam(m_traits.counts_per_rev, &m_cpr) &&
            ctx.bindParam(m_traits.gear_ratio, &m_ratio) && ctx.bindParam(m_traits.velocity_cutoff, &m_cutoff) &&
            ctx.bindParam(m_traits.invert, &m_invert, &invertChanged) &&
            ctx.bindSignal(m_traits.count, &m_measurement.count) &&
            ctx.bindSignal(m_traits.velocity, &m_measurement.velocity) &&
            ctx.bindSignal(m_traits.position, &m_measurement.position);
        if (!bound) { return false; }
        m_counter = m_traits.open(ctx, m_hw);
        return m_counter != nullptr;
    }

    void tick(const core::TickContext &t) override {
        m_counter->poll();
        hw::QuadratureSample sample{.count = 0, .time_us = t.now_us, .fresh = true};
        if (m_counter->read(sample) != core_os::kOk) {
            if (!m_fault) {
                m_fault = true;
                core_os::raiseDiag(m_traits.read_failed, m_instance);
            }
            // The count keeps its last value. A non-finite measurement makes
            // the controller output zero duty and reset on this tick.
            m_measurement.position = m_measurement.velocity = std::numeric_limits<float>::quiet_NaN();
            m_estimator.reset();
            return;
        }
        if (m_fault) {
            m_fault = false;
            core_os::clearDiag(m_traits.read_failed, m_instance);
        }
        const bool measured = m_counter->timing() == hw::SampleTiming::Measured;
        if (!sample.fresh) {
            // No new sample (a lost aux cycle): keep the measurement. With
            // nominal timing this tick's dt joins the next interval.
            if (!measured) { m_estimator.skip(t.dt_s); }
            return;
        }
        const int32_t raw = sample.count;
        // Negate in unsigned arithmetic, so INT32_MIN stays defined.
        const int32_t count = m_invert ? static_cast<int32_t>(0U - static_cast<uint32_t>(raw)) : raw;
        m_measurement.count = count;
        m_measurement.position = velocity_estimator::countsToRadians(count, m_cpr, m_ratio);
        if (sample.restart) {
            // The counter restarted (an aux reset or a new configuration):
            // the count continues, but the time since the previous sample is
            // no interval and the speed across the gap is unknown. Re-prime:
            // this sample is the new base and the velocity starts from 0
            // (design §4.6).
            m_estimator.reset();
            m_estimator.rebase(count);
            m_measurement.velocity = 0.F;
            m_sample_us = sample.time_us;
            m_have_sample = true;
            return;
        }
        if (!measured) {
            // The tick's dt, as the local counter always had.
            m_measurement.velocity = m_estimator.update(count, t.dt_s, m_cpr, m_ratio, m_cutoff);
            return;
        }
        // Measured: the time since the previous fresh sample. A sample that
        // is not after it (the sender's time base reset, or a reordered
        // reply) gives no interval: it becomes the new base and the velocity
        // stays, so the next interval pairs its own time and count.
        if (m_have_sample && sample.time_us <= m_sample_us) {
            m_estimator.rebase(count);
        } else {
            const float dt_s = m_have_sample ? static_cast<float>(sample.time_us - m_sample_us) * 1e-6F : 0.F;
            m_measurement.velocity = m_estimator.update(count, dt_s, m_cpr, m_ratio, m_cutoff);
        }
        m_sample_us = sample.time_us; m_have_sample = true;
    }

    void onArmTransition(bool) override { m_estimator.reset(); }

    core::Status runAction(uint16_t, const core::ActionArgs &, core::ActionOut &) override {
        return core::Status::fail(core::Result::InvalidArgument, core::Detail::UnknownRef);
    }

private:
    /// The count changes sign: re-prime the estimator so no velocity step appears.
    static void invertChanged(void *self, uint16_t) { static_cast<QuadratureLogic *>(self)->m_estimator.reset(); }

    const QuadratureTraits &m_traits;
    QuadratureHw m_hw;                                 // the type's bound hardware params
    std::unique_ptr<hw::QuadratureCounter> m_counter;  // set in start(), immutable after
    velocity_estimator::VelocityEstimator m_estimator;
    int64_t m_sample_us = 0;     // the previous fresh sample's time (measured timing)
    bool m_have_sample = false;
    uint8_t m_instance = 255;
    bool m_invert = false, m_fault = false;
    float m_cpr = 1440, m_ratio = 1, m_cutoff = 30;
};

core::Instance *make(const core::InstanceConfig &) { return createQuadrature(kQuadratureTraits); }
} // namespace

const QuadratureTraits kQuadratureTraits{
    .counts_per_rev = d::kCountsPerRev,
    .gear_ratio = d::kGearRatio,
    .velocity_cutoff = d::kVelocityCutoff,
    .invert = d::kInvert,
    .count = d::kCount,
    .velocity = d::kVelocity,
    .position = d::kPosition,
    .read_failed = codes::feedback_quadrature::kReadFailed,
    .open = openLocal,
};
core::Instance *createQuadrature(const QuadratureTraits &traits) { return new QuadratureLogic(traits); }
const core::ModuleType kQuadratureType{d::kDesc, make};
} // namespace mod_motor
