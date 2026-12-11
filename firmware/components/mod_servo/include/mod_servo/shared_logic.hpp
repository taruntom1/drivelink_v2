#pragma once

#include "core/instance.hpp"
#include "core_os/diag_sink.hpp"
#include "drivelink/protocol/defs.hpp"
#include "mod_servo/hardware.hpp"
#include <cstdint>
#include <memory>

/// The shared logic of `actuator.servo_pwm`, for a second instantiation (the
/// aux servo type, Phase 5). One compiled class; a type gives it a traits
/// struct: the ids of the items the logic owns, its diag codes, and an
/// `open` function that binds the type's own hardware params and opens its
/// backend. A type's `InitFailed` is resolved by the core from the type
/// itself. The type's descriptor must have every item the traits name, with
/// the value types `actuator.servo_pwm` has.
namespace mod_servo {

/// Storage for a servo type's own hardware params, bound by its `open`.
struct ServoHw {
    uint8_t pwm_pin = drivelink::protocol::defs::kNoGpio;
    uint8_t unit = drivelink::protocol::defs::kNoUnit;       ///< the PWM unit (D-87), validated by the core
    uint8_t ledc_timer = drivelink::protocol::defs::kNoUnit; ///< the LEDC timer where the MCU has one (D-70)
    uint32_t node = 0; ///< the aux type's `node` ref (wiringRef), unused locally
};

struct ServoTraits {
    // Params the logic binds.
    uint16_t pwm_freq_hz, min_pulse_us, max_pulse_us, min_angle, max_angle, limit_min, limit_max;
    uint16_t invert, disarm_mode, park_position, trim, max_speed;
    // Signals, the input and the actions.
    uint16_t target_position, applied_position, applied_pulse_us, output_active, waiting_for_command;
    uint16_t position_sp;
    uint16_t release, park;
    core_os::DiagCode driver_fault;   ///< latched, disarms
    core_os::DiagCode config_invalid; ///< latched, blocks ARM
    /// Start only, after the logic's own binds (`pwm_freq_hz` is bound and
    /// passed): bind the type's hardware params into `hw` and open the
    /// backend. On failure return nullptr, having called
    /// `ctx.fail(stage, err)` unless a bind was refused.
    std::unique_ptr<hw::ServoOutput> (*open)(core::InstanceContext &ctx, ServoHw &hw, uint16_t pwm_freq_hz);
};

/// `actuator.servo_pwm`'s traits: a GPIO pin on the local LEDC backend.
extern const ServoTraits kServoPwmTraits;

/// A new servo with `traits` (which must outlive it). For a
/// `ModuleType::create`.
core::Instance *createServoPwm(const ServoTraits &traits);

} // namespace mod_servo
