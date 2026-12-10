#pragma once

/// The aux raw-I/O types (design §4.2): the shared logic of the local motor
/// and servo types (`mod_motor/shared_logic.hpp`, `mod_servo/shared_logic.hpp`)
/// with the aux backends (`backends.hpp`) on a channel of the `link.aux` node
/// their `node` ref names. See README.md.

#include <array>

#include "core/module_type.hpp"

namespace mod_aux_link {

extern const core::ModuleType kAuxPwmDirType;     ///< actuator.aux_pwm_dir
extern const core::ModuleType kAuxQuadratureType; ///< feedback.aux_quadrature
extern const core::ModuleType kAuxServoPwmType;   ///< actuator.aux_servo_pwm
extern const core::ModuleType kAuxCascadePidType; ///< controller.aux_cascade_pid

/// The three, in type id order.
extern const std::array<const core::ModuleType *, 3> kAuxTypes;

} // namespace mod_aux_link
