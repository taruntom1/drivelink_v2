#pragma once

#include "core/instance.hpp"
#include "core_os/diag_sink.hpp"
#include "drivelink/protocol/defs.hpp"
#include "mod_motor/hardware.hpp"
#include <cstdint>
#include <memory>

/// The shared logic of `actuator.pwm_dir` and `feedback.quadrature`, for a
/// second instantiation (the aux types, Phase 5). The logic is one compiled
/// class each; a type gives it a traits struct: the ids of the items the
/// logic owns, its diag codes, and an `open` function that binds the type's
/// own hardware params and opens its backend. A type's `InitFailed` is
/// resolved by the core from the type itself.
///
/// The type's descriptor must have every item the traits name, with the
/// value types the local twin has.
namespace mod_motor {

// -- actuator.pwm_dir ---------------------------------------------------------

/// Storage for a PWM+DIR type's own hardware params, bound by its `open`.
struct PwmDirHw {
    uint8_t pwm_pin = drivelink::protocol::defs::kNoGpio;
    uint8_t dir_pin = drivelink::protocol::defs::kNoGpio;
    uint32_t pwm_freq_hz = 0;
    uint8_t unit = drivelink::protocol::defs::kNoUnit; ///< the PWM unit (D-87), validated by the core
    uint32_t node = 0; ///< the aux type's `node` ref (wiringRef), unused locally
};

struct PwmDirTraits {
    // The items the logic binds.
    uint16_t invert;       ///< bool param, locked while armed
    uint16_t duty_limit;   ///< f32 param
    uint16_t applied_duty; ///< f32 signal
    uint16_t forced;       ///< bool signal
    core_os::DiagCode driver_fault; ///< latched, disarms
    /// Start only, after the logic's own binds: bind the type's hardware
    /// params into `hw` and open the backend. On failure return nullptr,
    /// having called `ctx.fail(stage, err)` unless a bind was refused. The
    /// backend is taken last (an instance that fails after taking it would
    /// hold an output no emergency list stops).
    std::unique_ptr<hw::PwmDirOutput> (*open)(core::InstanceContext &ctx, PwmDirHw &hw);
};

/// `actuator.pwm_dir`'s traits: GPIO pins on the local MCPWM backend.
extern const PwmDirTraits kPwmDirTraits;

/// A new PWM+DIR actuator with `traits` (which must outlive it). For a
/// `ModuleType::create`.
core::Instance *createPwmDir(const PwmDirTraits &traits);

// -- feedback.quadrature ------------------------------------------------------

/// Storage for a quadrature type's own hardware params, bound by its `open`.
struct QuadratureHw {
    uint8_t pin_a = drivelink::protocol::defs::kNoGpio;
    uint8_t pin_b = drivelink::protocol::defs::kNoGpio;
    bool pullup = true;
    uint16_t glitch_ns = 0;
    uint8_t unit = drivelink::protocol::defs::kNoUnit; ///< the counter unit (D-87), validated by the core
    uint32_t node = 0; ///< the aux type's `node` ref (wiringRef), unused locally
};

struct QuadratureTraits {
    // The items the logic binds.
    uint16_t counts_per_rev;  ///< f32 param
    uint16_t gear_ratio;      ///< f32 param
    uint16_t velocity_cutoff; ///< f32 param
    uint16_t invert;          ///< bool param, locked while armed
    uint16_t count;           ///< i32 signal
    uint16_t velocity;        ///< f32 signal
    uint16_t position;        ///< f32 signal
    core_os::DiagCode read_failed; ///< latched, disarms
    /// As PwmDirTraits::open.
    std::unique_ptr<hw::QuadratureCounter> (*open)(core::InstanceContext &ctx, QuadratureHw &hw);
};

/// `feedback.quadrature`'s traits: GPIO pins on the local PCNT backend.
extern const QuadratureTraits kQuadratureTraits;

/// A new quadrature feedback with `traits` (which must outlive it).
core::Instance *createQuadrature(const QuadratureTraits &traits);

} // namespace mod_motor
