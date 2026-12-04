#pragma once

/// The aux backends (design §4.2): the driver seams of the shared motor and
/// servo logic (`mod_motor/hardware.hpp`, `mod_servo/hardware.hpp`) over one
/// channel of a `link.aux` node's engine. The aux types
/// (`actuator.aux_pwm_dir`, `feedback.aux_quadrature`,
/// `actuator.aux_servo_pwm`) are the shared logic with these backends.
///
/// - Writes store into the channel's atomic command slot; the node's next
///   exchange carries it. A force sets the channel's force bit. These may run
///   on the monitor (emergency stop) concurrently with the loop.
/// - Reads take the channel's reading from the node's latest good reply,
///   which the node polled at the start of the same tick (it ticks first).
/// - A channel fault bit in the reply is a write or read error, so the shared
///   logic raises its own `DriverFault` or `ReadFailed`.
/// - `poll()` (the loop, once per tick) raises the type's `ConfigRejected`
///   while the aux refuses the channel, and clears it once a CONFIGURE
///   accepts it.
///
/// The core destroys instances in layout order, so the node goes before the
/// aux instances that use it: a backend never touches the engine from its
/// destructor, and every call that may come from its owner's destructor (the
/// servo logic stops its output there) checks the node's lifetime flag first.

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>

#include "core_os/diag_sink.hpp"
#include "core_os/types.hpp"
#include "mod_aux_link/engine.hpp"
#include "mod_motor/hardware.hpp"
#include "mod_servo/hardware.hpp"

namespace mod_aux_link {

/// The error a write or read returns while the aux reports a fault on the
/// channel (the shared logic only tests for non-zero).
inline constexpr core_os::Err kChannelFault = -2;

/// The full-scale duty on the wire: duty 1.0 is 32767 (`i16`, aux-link.md).
inline constexpr float kDutyScale = 32767.F;

/// The node's lifetime flag (`Node::lifetime()`): true while the engine exists.
using Lifetime = std::shared_ptr<const std::atomic<bool>>;

/// Raises and clears one channel's latched ConfigRejected from the loop.
class RejectedFlag {
public:
    RejectedFlag(const core_os::DiagCode &code, uint8_t instance) : m_code(code), m_instance(instance) {}
    RejectedFlag(const RejectedFlag &) = delete;
    RejectedFlag &operator=(const RejectedFlag &) = delete;
    ~RejectedFlag() { update(false); }

    void update(bool rejected);
    bool active() const { return m_active; }

private:
    core_os::DiagCode m_code;
    uint8_t m_instance;
    bool m_active = false;
};

/// A motor channel: duty slot and force bit. Created forced (as every motor
/// channel of the engine starts).
class AuxPwmDirOutput final : public mod_motor::hw::PwmDirOutput {
public:
    AuxPwmDirOutput(AuxLinkEngine &engine, Lifetime alive, size_t channel, const core_os::DiagCode &rejected,
                    uint8_t instance);

    core_os::Err write(float duty) override;
    core_os::Err forceLow() override;
    core_os::Err releaseForce() override;
    void poll() override;

    /// The signed wire duty for `duty` in [-1, 1] (clamped, non-finite 0).
    static int16_t wireDuty(float duty);

private:
    bool live() const { return m_alive->load(std::memory_order_seq_cst); }

    AuxLinkEngine &m_engine;
    Lifetime m_alive;
    size_t m_channel;
    RejectedFlag m_rejected;
};

/// An encoder channel: the aux's count and its sample time on DriveLink's
/// clock (`SampleTiming::Measured`), not fresh on a lost cycle. The count
/// continues across an aux reset and a new configuration (design §4.6): the
/// first sample after one continues the last count and is a `restart`.
class AuxQuadratureCounter final : public mod_motor::hw::QuadratureCounter {
public:
    AuxQuadratureCounter(AuxLinkEngine &engine, Lifetime alive, size_t channel, const core_os::DiagCode &rejected,
                         uint8_t instance);

    core_os::Err read(mod_motor::hw::QuadratureSample &sample) override;
    mod_motor::hw::SampleTiming timing() const override { return mod_motor::hw::SampleTiming::Measured; }
    void poll() override;

private:
    bool live() const { return m_alive->load(std::memory_order_seq_cst); }

    AuxLinkEngine &m_engine;
    Lifetime m_alive;
    size_t m_channel;
    RejectedFlag m_rejected;
    bool m_have_sample = false;
    uint32_t m_offset = 0;     ///< added to the aux's count (unsigned: wraps as the count does)
    int32_t m_last_count = 0;  ///< the last count reported
    uint32_t m_reset_count = 0; ///< the node's reset count at the last sample
    uint16_t m_epoch = 0;       ///< the node's epoch at the last sample
};

/// A servo channel: the output and fallback pulses in µs, converted from the
/// shared logic's 14-bit duty ticks at the channel's PWM frequency. Created
/// stopped, with no fallback.
class AuxServoOutput final : public mod_servo::hw::ServoOutput {
public:
    AuxServoOutput(AuxLinkEngine &engine, Lifetime alive, size_t channel, uint16_t pwm_freq_hz,
                   const core_os::DiagCode &rejected, uint8_t instance);

    core_os::Err writeDuty(uint32_t duty_ticks) override;
    core_os::Err stop() override;
    uint32_t resolutionBits() const override { return mod_servo::hw::kDutyResolutionBits; }
    void setFallback(uint32_t duty_ticks) override;
    void poll() override;

    /// The pulse in µs that `duty_ticks` gives at `pwm_freq_hz` (rounded,
    /// at most 65535).
    static uint16_t ticksToUs(uint32_t duty_ticks, uint16_t pwm_freq_hz);

private:
    bool live() const { return m_alive->load(std::memory_order_seq_cst); }

    AuxLinkEngine &m_engine;
    Lifetime m_alive;
    size_t m_channel;
    uint16_t m_pwm_freq_hz;
    RejectedFlag m_rejected;
};

} // namespace mod_aux_link
