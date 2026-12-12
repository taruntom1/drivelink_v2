#include "mod_servo/modules.hpp"
#include "mod_servo/hardware.hpp"
#include "mod_servo/shared_logic.hpp"
#include "core/instance.hpp"
#include "core/ram_estimate.hpp"
#include "core_os/atomics.hpp"
#include "core_os/clock.hpp"
#include "core_os/diag_sink.hpp"
#include "drivelink/protocol/gen/diag_codes.hpp"
#include "drivelink/protocol/gen/type_actuator_servo_pwm.hpp"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <memory>

namespace mod_servo {
namespace {

namespace defs = drivelink::protocol::defs;
namespace d = defs::actuator_servo_pwm;
namespace codes = defs::diag::codes::actuator_servo_pwm;

// actuator_servo_pwm.InitFailed arg0 stages (documented in diag_codes.yaml).
constexpr uint32_t kStartStagePin = 1;
constexpr uint32_t kStartStageDriver = 2;

enum class DisarmMode : uint8_t {
    StopPwm = 0,
    HoldPark = 1,
};

static_assert(core_os::lockFreeAtomic<bool>() && core_os::lockFreeAtomic<uint32_t>());

/// Convert a pulse width in microseconds to LEDC duty ticks at `resolution_bits`,
/// rounding to the nearest tick and clamping strictly below 100% duty.
uint32_t pulseUsToTicks(float pulse_us, uint16_t pwm_freq_hz, uint32_t resolution_bits)
{
    const uint32_t scale = 1U << resolution_bits;
    const uint32_t max_ticks = (scale > 2U) ? (scale - 2U) : 1U;
    const double raw = std::round((static_cast<double>(pulse_us) * static_cast<double>(pwm_freq_hz) *
                                   static_cast<double>(scale)) / 1'000'000.0);
    if (!(raw >= 1.0)) {
        return 1U;
    }
    if (raw >= static_cast<double>(max_ticks)) {
        return max_ticks;
    }
    return static_cast<uint32_t>(raw);
}

/// The local type's hardware: a GPIO pin on the LEDC backend.
std::unique_ptr<hw::ServoOutput> openLocal(core::InstanceContext &ctx, ServoHw &hw, uint16_t pwm_freq_hz)
{
    if (!ctx.bindParam(d::kPwmPin, &hw.pwm_pin) || !ctx.bindParam(d::kUnit, &hw.unit) ||
        !ctx.bindParam(d::kLedcTimer, &hw.ledc_timer)) {
        return nullptr;
    }
    if (hw.pwm_pin == defs::kNoGpio || hw.unit == defs::kNoUnit) {
        ctx.fail(kStartStagePin, -1);
        return nullptr;
    }
    core_os::Err err = core_os::kOk;
    auto out = hw::openServoPwm(hw.unit, hw.ledc_timer, hw.pwm_pin, pwm_freq_hz, err);
    if (!out) {
        ctx.fail(kStartStageDriver, err != core_os::kOk ? err : -1);
    }
    return out;
}

/// A standalone directly-commanded positional RC PWM servo: the logic of
/// actuator.servo_pwm, for any type with its traits.
///
/// The hardware output starts forced low. While disarmed or after an
/// emergencyStop(), the output follows `disarm_mode` (`stop_pwm` forces low;
/// `hold_park` outputs precomputed `park_position` pulses), except that
/// `DriverFault`, `ConfigInvalid`, and instance destruction always force low.
///
/// Concurrency: `emergencyStop()` may run on the monitor task concurrently with
/// `tick()`, `onArmTransition()`, and `runAction()` on the owning loop. Every
/// emergency stop bumps `m_stop_epoch` and closes `m_stopped` before touching
/// hardware; active writes and ARM releases check `m_stop_epoch` afterward so a
/// monitor stop is never undone by a racing loop write or release.
class ServoPwmLogic final : public core::Instance {
public:
    explicit ServoPwmLogic(const ServoTraits &traits) : m_traits(traits) {}

    ~ServoPwmLogic() override
    {
        if (m_out) {
            (void)m_out->stop();
            m_out.reset();
        }
        if (m_config_diag_raised) {
            core_os::clearDiag(m_traits.config_invalid, m_instance);
            m_config_diag_raised = false;
        }
        if (m_fault_raised.exchange(false, std::memory_order_seq_cst)) {
            core_os::clearDiag(m_traits.driver_fault, m_instance);
        }
    }

    bool start(core::InstanceContext &ctx) override
    {
        m_instance = ctx.instanceId();
        const ServoTraits &t = m_traits;
        const bool bound =
            ctx.bindParam(t.pwm_freq_hz, &m_pwm_freq_hz) &&
            ctx.bindParam(t.min_pulse_us, &m_min_pulse_us, &onConfigChanged) &&
            ctx.bindParam(t.max_pulse_us, &m_max_pulse_us, &onConfigChanged) &&
            ctx.bindParam(t.min_angle, &m_min_angle, &onConfigChanged) &&
            ctx.bindParam(t.max_angle, &m_max_angle, &onConfigChanged) &&
            ctx.bindParam(t.limit_min, &m_limit_min, &onConfigChanged) &&
            ctx.bindParam(t.limit_max, &m_limit_max, &onConfigChanged) &&
            ctx.bindParam(t.invert, &m_invert, &onConfigChanged) &&
            ctx.bindParam(t.disarm_mode, &m_disarm_mode, &onConfigChanged) &&
            ctx.bindParam(t.park_position, &m_park_position, &onConfigChanged) &&
            ctx.bindParam(t.trim, &m_trim, &onConfigChanged) &&
            ctx.bindParam(t.max_speed, &m_max_speed) &&
            ctx.bindSignal(t.target_position, &m_sig_target_position) &&
            ctx.bindSignal(t.applied_position, &m_sig_applied_position) &&
            ctx.bindSignal(t.applied_pulse_us, &m_sig_applied_pulse_us) &&
            ctx.bindSignal(t.output_active, &m_sig_output_active) &&
            ctx.bindSignal(t.waiting_for_command, &m_sig_waiting_for_command) &&
            ctx.bindInput(t.position_sp, &m_position_sp, &m_position_receipt_us);
        if (!bound) {
            return false;
        }
        // Acquire hardware last: an instance that fails before this holds no
        // LEDC channel or timer.
        m_out = t.open(ctx, m_hw, m_pwm_freq_hz);
        if (!m_out) {
            return false;
        }
        const uint32_t res_bits = m_out->resolutionBits();
        m_resolution_bits = (res_bits >= 1U && res_bits <= 20U) ? res_bits : hw::kDutyResolutionBits;

        recomputeConfig();
        applyInitialDisarmOutput();
        publishFallback();
        return true;
    }

    void tick(const core::TickContext &t) override
    {
        m_out->poll();
        tickOutput(t);
        publishFallback();
    }

    void onArmTransition(bool armed) override
    {
        armTransition(armed);
        publishFallback();
    }

    void emergencyStop() override
    {
        if (m_out) {
            applyEmergencyOutput();
        }
    }

private:
    void tickOutput(const core::TickContext &t)
    {
        if (m_stopped.load(std::memory_order_acquire)) {
            tickStopped();
            return;
        }
        if (m_config_invalid.load(std::memory_order_acquire)) {
            applyEmergencyOutput(true);
            syncStoppedSignals();
            return;
        }

        if (m_position_receipt_us > m_boundary_us) {
            m_boundary_us = m_position_receipt_us;
            if (std::isfinite(m_position_sp)) {
                m_target_pos = std::clamp(m_position_sp, m_limit_min, m_limit_max);
                m_waiting = false;
                m_has_target = true;
            }
        }

        if (m_waiting) {
            tickArmedWaiting();
            return;
        }

        if (!m_has_target) {
            tickArmedUnpowered(false);
            return;
        }

        float next_pos = m_target_pos;
        if (m_energized && m_max_speed > 0.0F && std::isfinite(m_applied_pos)) {
            const float max_step = m_max_speed * std::max(t.dt_s, 0.0F);
            const float delta = m_target_pos - m_applied_pos;
            if (std::fabs(delta) > max_step) {
                next_pos = m_applied_pos + std::copysign(max_step, delta);
            }
        }

        const float pulse_us = angleToPulseUs(next_pos);
        const uint32_t ticks = pulseUsToTicks(pulse_us, m_pwm_freq_hz, m_resolution_bits);
        const uint32_t epoch = m_stop_epoch.load(std::memory_order_seq_cst);
        const core_os::Err err = m_out->writeDuty(ticks);
        if (err != core_os::kOk) {
            raiseFault();
            applyEmergencyOutput(true);
            m_waiting = false;
            syncStoppedSignals();
            return;
        }
        if (m_stop_epoch.load(std::memory_order_seq_cst) != epoch ||
            m_stopped.load(std::memory_order_seq_cst)) {
            // Monitor raced during writeDuty(): re-apply so stop/park wins.
            applyEmergencyOutput();
            m_waiting = false;
            syncDisarmSignalsAfterEmergency();
            return;
        }

        m_energized = true;
        m_applied_pos = next_pos;
        m_applied_pulse_us = pulse_us;
        updateFault(m_stop_failed.load(std::memory_order_seq_cst));
        m_sig_output_active = true;
        m_sig_target_position = m_target_pos;
        m_sig_applied_position = m_applied_pos;
        m_sig_applied_pulse_us = m_applied_pulse_us;
        m_sig_waiting_for_command = false;
    }

public:
    core::Status runAction(uint16_t id, const core::ActionArgs &in, core::ActionOut &out) override
    {
        const core::Status status = action(id, in, out);
        publishFallback();
        return status;
    }

private:
    void armTransition(bool armed)
    {
        m_armed = armed;
        m_boundary_us = 0;
        if (!armed) {
            m_waiting = false;
            m_has_target = false;
            applyEmergencyOutput();
            syncDisarmSignalsAfterEmergency();
            return;
        }

        m_waiting = true;
        m_has_target = false;
        const uint32_t epoch = m_stop_epoch.load(std::memory_order_seq_cst);
        if (!m_config_invalid.load(std::memory_order_acquire) &&
            !m_fault_raised.load(std::memory_order_acquire)) {
            m_stopped.store(false, std::memory_order_seq_cst);
            if (m_stop_epoch.load(std::memory_order_seq_cst) != epoch) {
                applyEmergencyOutput();
                m_waiting = false;
                syncDisarmSignalsAfterEmergency();
                return;
            }
        }
        if (m_energized && m_hold_park.load(std::memory_order_acquire) &&
            !m_config_invalid.load(std::memory_order_acquire)) {
            const float park_pos = clampedParkPosition();
            const float park_pulse = angleToPulseUs(park_pos);
            m_target_pos = park_pos;
            m_applied_pos = park_pos;
            m_applied_pulse_us = park_pulse;
            m_sig_output_active = true;
            m_sig_target_position = park_pos;
            m_sig_applied_position = park_pos;
            m_sig_applied_pulse_us = park_pulse;
            m_sig_waiting_for_command = true;
        } else {
            m_energized = false;
            m_target_pos = 0.0F;
            m_applied_pos = 0.0F;
            m_applied_pulse_us = 0.0F;
            m_sig_output_active = false;
            m_sig_target_position = 0.0F;
            m_sig_applied_position = 0.0F;
            m_sig_applied_pulse_us = 0.0F;
            m_sig_waiting_for_command = !m_stopped.load(std::memory_order_acquire);
        }
    }

    core::Status action(uint16_t id, const core::ActionArgs &, core::ActionOut &)
    {
        if (id != m_traits.release && id != m_traits.park) {
            return core::Status::fail(core::Result::InvalidArgument, core::Detail::UnknownRef);
        }
        if (!m_armed || m_stopped.load(std::memory_order_acquire)) {
            return core::Status::fail(core::Result::NotArmed, core::Detail::WrongState);
        }
        if (id == m_traits.release) {
            const uint32_t epoch = m_stop_epoch.load(std::memory_order_seq_cst);
            const core_os::Err err = m_out->stop();
            if (err != core_os::kOk) {
                raiseFault();
                applyEmergencyOutput(true);
                m_waiting = false;
                syncStoppedSignals();
                return core::Status::fail(core::Result::Fault, core::Detail::None);
            }
            if (m_stop_epoch.load(std::memory_order_seq_cst) != epoch ||
                m_stopped.load(std::memory_order_seq_cst)) {
                applyEmergencyOutput();
                m_waiting = false;
                syncDisarmSignalsAfterEmergency();
                return core::Status::fail(core::Result::NotArmed, core::Detail::WrongState);
            }
            m_energized = false;
            m_waiting = true;
            m_has_target = false;
            m_boundary_us = std::max(m_position_receipt_us, core_os::nowUs());
            m_target_pos = 0.0F;
            m_applied_pos = 0.0F;
            m_applied_pulse_us = 0.0F;
            m_sig_output_active = false;
            m_sig_target_position = 0.0F;
            m_sig_applied_position = 0.0F;
            m_sig_applied_pulse_us = 0.0F;
            m_sig_waiting_for_command = true;
            return core::Status::success();
        }
        // id == m_traits.park
        m_target_pos = clampedParkPosition();
        m_waiting = false;
        m_has_target = true;
        m_boundary_us = std::max(m_position_receipt_us, core_os::nowUs());
        return core::Status::success();
    }

    static void onConfigChanged(void *self, uint16_t)
    {
        static_cast<ServoPwmLogic *>(self)->recomputeConfig();
    }

    /// The pulse an aux applies when its watchdog trips (design §4.4): the
    /// park pulse when hold_park is active, the config is valid and there is
    /// no DriverFault; otherwise 0 (stop pulses). Loop only: called after
    /// start, every tick, every arm transition and every action, and passed
    /// to the backend only when it changed, so a fault raised by the monitor
    /// reaches it at the loop's next tick, before the next frame.
    void publishFallback()
    {
        const bool park = m_hold_park.load(std::memory_order_acquire) &&
            !m_config_invalid.load(std::memory_order_acquire) &&
            !m_fault_raised.load(std::memory_order_acquire);
        const uint32_t ticks = park ? m_park_ticks.load(std::memory_order_acquire) : 0U;
        if (ticks != m_fallback_ticks) {
            m_fallback_ticks = ticks;
            m_out->setFallback(ticks);
        }
    }

    bool checkConfig() const
    {
        if (m_pwm_freq_hz == 0U) {
            return false;
        }
        if (m_min_pulse_us >= m_max_pulse_us) {
            return false;
        }
        if (static_cast<uint64_t>(m_max_pulse_us) * static_cast<uint64_t>(m_pwm_freq_hz) >= 1'000'000ULL) {
            return false;
        }
        if (!std::isfinite(m_min_angle) || !std::isfinite(m_max_angle) || !(m_min_angle < m_max_angle)) {
            return false;
        }
        if (!std::isfinite(m_limit_min) || !std::isfinite(m_limit_max) || !(m_limit_min <= m_limit_max)) {
            return false;
        }
        if (m_limit_min < m_min_angle || m_limit_max > m_max_angle) {
            return false;
        }
        if (!std::isfinite(m_park_position)) {
            return false;
        }
        return true;
    }

    float clampedParkPosition() const
    {
        return std::clamp(m_park_position, m_limit_min, m_limit_max);
    }

    float angleToPulseUs(float pos) const
    {
        const float trim = std::isfinite(m_trim) ? m_trim : 0.0F;
        const float span = m_max_angle - m_min_angle;
        float u = (pos + trim - m_min_angle) / span;
        u = std::clamp(u, 0.0F, 1.0F);
        if (m_invert) {
            u = 1.0F - u;
        }
        return static_cast<float>(m_min_pulse_us) +
               u * static_cast<float>(m_max_pulse_us - m_min_pulse_us);
    }

    void recomputeConfig()
    {
        const bool valid = checkConfig();
        const bool hold_park = (m_disarm_mode == DisarmMode::HoldPark);
        if (valid) {
            const float park_pos = clampedParkPosition();
            const float park_pulse = angleToPulseUs(park_pos);
            const uint32_t park_ticks = pulseUsToTicks(park_pulse, m_pwm_freq_hz, m_resolution_bits);
            m_park_ticks.store(park_ticks, std::memory_order_release);
        }
        m_hold_park.store(hold_park, std::memory_order_release);
        m_config_invalid.store(!valid, std::memory_order_release);

        if (!valid) {
            if (!m_config_diag_raised) {
                m_config_diag_raised = true;
                core_os::raiseDiag(m_traits.config_invalid, m_instance);
            }
            if (m_out && m_stopped.load(std::memory_order_acquire)) {
                (void)m_out->stop();
                syncStoppedSignals();
            }
        } else if (m_config_diag_raised) {
            m_config_diag_raised = false;
            core_os::clearDiag(m_traits.config_invalid, m_instance);
        }
    }

    void applyInitialDisarmOutput()
    {
        if (m_hold_park.load(std::memory_order_acquire) &&
            !m_config_invalid.load(std::memory_order_acquire)) {
            const float park_pos = clampedParkPosition();
            const float park_pulse = angleToPulseUs(park_pos);
            const uint32_t ticks = m_park_ticks.load(std::memory_order_acquire);
            if (m_out->writeDuty(ticks) == core_os::kOk) {
                m_energized = true;
                m_target_pos = park_pos;
                m_applied_pos = park_pos;
                m_applied_pulse_us = park_pulse;
                m_sig_output_active = true;
                m_sig_target_position = park_pos;
                m_sig_applied_position = park_pos;
                m_sig_applied_pulse_us = park_pulse;
                m_sig_waiting_for_command = false;
                return;
            }
            (void)m_out->stop();
            raiseFault();
        }
        syncStoppedSignals();
    }

    /// Close the gate and enforce stop_pwm or hold_park. Safe on both the
    /// owning loop and the monitor task (touches only atomics and `m_out`).
    void applyEmergencyOutput(bool force_low_only = false)
    {
        m_stop_epoch.fetch_add(1U, std::memory_order_seq_cst);
        m_stopped.store(true, std::memory_order_seq_cst);
        const bool hard_stop = force_low_only ||
            !m_hold_park.load(std::memory_order_acquire) ||
            m_config_invalid.load(std::memory_order_acquire) ||
            m_fault_raised.load(std::memory_order_acquire);
        core_os::Err err = core_os::kOk;
        if (hard_stop) {
            err = m_out->stop();
        } else {
            err = m_out->writeDuty(m_park_ticks.load(std::memory_order_acquire));
            if (err != core_os::kOk) {
                (void)m_out->stop();
            }
        }
        m_stop_failed.store(err != core_os::kOk, std::memory_order_seq_cst);
        if (err != core_os::kOk) {
            raiseFault();
        }
    }

    void tickStopped()
    {
        const bool park_mode = m_hold_park.load(std::memory_order_acquire) &&
            !m_config_invalid.load(std::memory_order_acquire);
        // Outside hold_park, and in hold_park after a failed stop, stop first.
        if (!park_mode || m_stop_failed.load(std::memory_order_seq_cst)) {
            const uint32_t epoch = m_stop_epoch.load(std::memory_order_seq_cst);
            const core_os::Err err = m_out->stop();
            if (err != core_os::kOk) {
                m_stop_failed.store(true, std::memory_order_seq_cst);
                updateFault(true);
                syncStoppedSignals();
                return;
            }
            if (m_stop_epoch.load(std::memory_order_seq_cst) == epoch) {
                m_stop_failed.store(false, std::memory_order_seq_cst);
            }
            if (!park_mode || m_stop_failed.load(std::memory_order_seq_cst)) {
                updateFault(m_stop_failed.load(std::memory_order_seq_cst));
                syncStoppedSignals();
                return;
            }
            // hold_park: the stop worked; the park write below decides the fault.
        }

        // Disarmed in hold_park with valid config: keep the park pulse updated
        // (e.g. if trim or park_position changed while disarmed). A DriverFault
        // clears only when this write succeeds, so it stays raised (and the
        // output stopped) while the write keeps failing, instead of clearing
        // on every successful stop.
        const float park_pos = clampedParkPosition();
        const float park_pulse = angleToPulseUs(park_pos);
        const uint32_t ticks = pulseUsToTicks(park_pulse, m_pwm_freq_hz, m_resolution_bits);
        const uint32_t epoch = m_stop_epoch.load(std::memory_order_seq_cst);
        const core_os::Err err = m_out->writeDuty(ticks);
        if (err != core_os::kOk) {
            updateFault(true);
            applyEmergencyOutput(true);
            syncStoppedSignals();
            return;
        }
        if (m_stop_epoch.load(std::memory_order_seq_cst) != epoch) {
            applyEmergencyOutput();
            syncDisarmSignalsAfterEmergency();
            return;
        }
        m_stop_failed.store(false, std::memory_order_seq_cst);
        updateFault(false);
        m_energized = true;
        m_target_pos = park_pos;
        m_applied_pos = park_pos;
        m_applied_pulse_us = park_pulse;
        m_sig_output_active = true;
        m_sig_target_position = park_pos;
        m_sig_applied_position = park_pos;
        m_sig_applied_pulse_us = park_pulse;
        m_sig_waiting_for_command = false;
    }

    void tickArmedWaiting()
    {
        if (m_energized && m_hold_park.load(std::memory_order_acquire)) {
            const float park_pos = clampedParkPosition();
            const float park_pulse = angleToPulseUs(park_pos);
            const uint32_t ticks = pulseUsToTicks(park_pulse, m_pwm_freq_hz, m_resolution_bits);
            const uint32_t epoch = m_stop_epoch.load(std::memory_order_seq_cst);
            const core_os::Err err = m_out->writeDuty(ticks);
            if (err != core_os::kOk) {
                raiseFault();
                applyEmergencyOutput(true);
                m_waiting = false;
                syncStoppedSignals();
                return;
            }
            if (m_stop_epoch.load(std::memory_order_seq_cst) != epoch ||
                m_stopped.load(std::memory_order_seq_cst)) {
                applyEmergencyOutput();
                m_waiting = false;
                syncDisarmSignalsAfterEmergency();
                return;
            }
            m_target_pos = park_pos;
            m_applied_pos = park_pos;
            m_applied_pulse_us = park_pulse;
            updateFault(m_stop_failed.load(std::memory_order_seq_cst));
            m_sig_output_active = true;
            m_sig_target_position = park_pos;
            m_sig_applied_position = park_pos;
            m_sig_applied_pulse_us = park_pulse;
            m_sig_waiting_for_command = true;
            return;
        }
        tickArmedUnpowered(true);
    }

    void tickArmedUnpowered(bool waiting)
    {
        const uint32_t epoch = m_stop_epoch.load(std::memory_order_seq_cst);
        const core_os::Err err = m_out->stop();
        if (err != core_os::kOk) {
            raiseFault();
            applyEmergencyOutput(true);
            m_waiting = false;
            syncStoppedSignals();
            return;
        }
        if (m_stop_epoch.load(std::memory_order_seq_cst) != epoch ||
            m_stopped.load(std::memory_order_seq_cst)) {
            applyEmergencyOutput();
            m_waiting = false;
            syncDisarmSignalsAfterEmergency();
            return;
        }
        updateFault(m_stop_failed.load(std::memory_order_seq_cst));
        m_energized = false;
        m_target_pos = 0.0F;
        m_applied_pos = 0.0F;
        m_applied_pulse_us = 0.0F;
        m_sig_output_active = false;
        m_sig_target_position = 0.0F;
        m_sig_applied_position = 0.0F;
        m_sig_applied_pulse_us = 0.0F;
        m_sig_waiting_for_command = waiting;
    }

    void syncStoppedSignals()
    {
        m_energized = false;
        m_target_pos = 0.0F;
        m_applied_pos = 0.0F;
        m_applied_pulse_us = 0.0F;
        m_sig_output_active = false;
        m_sig_target_position = 0.0F;
        m_sig_applied_position = 0.0F;
        m_sig_applied_pulse_us = 0.0F;
        m_sig_waiting_for_command = false;
    }

    void syncDisarmSignalsAfterEmergency()
    {
        if (m_hold_park.load(std::memory_order_acquire) &&
            !m_config_invalid.load(std::memory_order_acquire) &&
            !m_fault_raised.load(std::memory_order_acquire) &&
            !m_stop_failed.load(std::memory_order_acquire)) {
            const float park_pos = clampedParkPosition();
            const float park_pulse = angleToPulseUs(park_pos);
            m_energized = true;
            m_target_pos = park_pos;
            m_applied_pos = park_pos;
            m_applied_pulse_us = park_pulse;
            m_sig_output_active = true;
            m_sig_target_position = park_pos;
            m_sig_applied_position = park_pos;
            m_sig_applied_pulse_us = park_pulse;
            m_sig_waiting_for_command = false;
        } else {
            syncStoppedSignals();
        }
    }

    /// Either side. Flag is set before raising so a concurrent clear by the
    /// loop either precedes the raise or observes the flag.
    void raiseFault()
    {
        m_fault_raised.store(true, std::memory_order_seq_cst);
        core_os::raiseDiag(m_traits.driver_fault, m_instance);
    }

    /// Loop side: DriverFault stays active until a tick whose hardware call
    /// and last emergency stop both succeeded.
    void updateFault(bool faulty)
    {
        if (faulty) {
            if (!m_fault_raised.load(std::memory_order_seq_cst)) {
                raiseFault();
            }
        } else if (m_fault_raised.exchange(false, std::memory_order_seq_cst)) {
            core_os::clearDiag(m_traits.driver_fault, m_instance);
            if (m_stop_failed.load(std::memory_order_seq_cst)) {
                raiseFault();
            }
        }
    }

    const ServoTraits &m_traits;
    ServoHw m_hw; // the type's bound hardware params

    // Cross-thread state (loop + monitor).
    std::unique_ptr<hw::ServoOutput> m_out; // set in start(), immutable after
    std::atomic<bool> m_stopped{true};
    std::atomic<uint32_t> m_stop_epoch{0};
    std::atomic<bool> m_fault_raised{false};
    std::atomic<bool> m_stop_failed{false};
    std::atomic<bool> m_config_invalid{false};
    std::atomic<bool> m_hold_park{false};
    std::atomic<uint32_t> m_park_ticks{0};

    // Setup / bound parameters (loop-owned after start()).
    uint8_t m_instance = 255;
    uint32_t m_resolution_bits = hw::kDutyResolutionBits;
    uint32_t m_fallback_ticks = 0; // the last value given to setFallback (loop-owned)
    uint16_t m_pwm_freq_hz = 50;
    uint16_t m_min_pulse_us = 1000;
    uint16_t m_max_pulse_us = 2000;
    float m_min_angle = -1.5707964F;
    float m_max_angle = 1.5707964F;
    float m_limit_min = -1.5707964F;
    float m_limit_max = 1.5707964F;
    bool m_invert = false;
    DisarmMode m_disarm_mode = DisarmMode::StopPwm;
    float m_park_position = 0.0F;
    float m_trim = 0.0F;
    float m_max_speed = 0.0F;

    // Input & receipt tracking (loop-owned).
    float m_position_sp = 0.0F;
    int64_t m_position_receipt_us = 0;
    int64_t m_boundary_us = 0;

    // Loop-owned motion/safety state.
    bool m_armed = false;
    bool m_waiting = false;
    bool m_has_target = false;
    bool m_energized = false;
    bool m_config_diag_raised = false;
    float m_target_pos = 0.0F;
    float m_applied_pos = 0.0F;
    float m_applied_pulse_us = 0.0F;

    // Bound signals (loop-owned).
    float m_sig_target_position = 0.0F;
    float m_sig_applied_position = 0.0F;
    float m_sig_applied_pulse_us = 0.0F;
    bool m_sig_output_active = false;
    bool m_sig_waiting_for_command = false;
};

static_assert(sizeof(ServoPwmLogic) + 128 <= core::kModuleRamBytes,
              "ServoPwmLogic plus HAL state must fit inside core::kModuleRamBytes");

core::Instance *make(const core::InstanceConfig &)
{
    return createServoPwm(kServoPwmTraits);
}

} // namespace

const ServoTraits kServoPwmTraits{
    .pwm_freq_hz = d::kPwmFreqHz,
    .min_pulse_us = d::kMinPulseUs,
    .max_pulse_us = d::kMaxPulseUs,
    .min_angle = d::kMinAngle,
    .max_angle = d::kMaxAngle,
    .limit_min = d::kLimitMin,
    .limit_max = d::kLimitMax,
    .invert = d::kInvert,
    .disarm_mode = d::kDisarmMode,
    .park_position = d::kParkPosition,
    .trim = d::kTrim,
    .max_speed = d::kMaxSpeed,
    .target_position = d::kTargetPosition,
    .applied_position = d::kAppliedPosition,
    .applied_pulse_us = d::kAppliedPulseUs,
    .output_active = d::kOutputActive,
    .waiting_for_command = d::kWaitingForCommand,
    .position_sp = d::kPositionSp,
    .release = d::kRelease,
    .park = d::kPark,
    .driver_fault = codes::kDriverFault,
    .config_invalid = codes::kConfigInvalid,
    .open = openLocal,
};

core::Instance *createServoPwm(const ServoTraits &traits)
{
    return new ServoPwmLogic(traits);
}

const core::ModuleType kServoPwmType{d::kDesc, make};

} // namespace mod_servo
