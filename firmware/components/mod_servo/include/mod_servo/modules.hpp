#pragma once

#include "core/module_type.hpp"

namespace mod_servo {

/// The `actuator.servo_pwm` module type. Needs a driver backend (`hardware.hpp`):
/// the device's LEDC driver (`module_adapters_idf/src/servo_hw_idf.cpp`), the vdev simulator,
/// or the native test fake.
extern const core::ModuleType kServoPwmType;

} // namespace mod_servo
