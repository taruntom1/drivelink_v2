// The local motor backend for drivelink-vdev: none. vdev does not register
// actuator.pwm_dir or feedback.quadrature, but it links their shared logic
// (mod_motor/src/pwm_dir.cpp, quadrature.cpp) for the aux types, and that
// logic names the local factories. They fail as a board without the driver
// would.
#include "mod_motor/hardware.hpp"

namespace mod_motor::hw {

namespace {
constexpr core_os::Err kErrNotSupported = 0x106; // ESP_ERR_NOT_SUPPORTED
} // namespace

std::unique_ptr<PwmDirOutput> openPwmDir(uint8_t, uint8_t, uint8_t, uint32_t, core_os::Err &err)
{
    err = kErrNotSupported;
    return nullptr;
}

std::unique_ptr<QuadratureCounter> openQuadrature(uint8_t, uint8_t, uint8_t, bool, uint16_t, core_os::Err &err)
{
    err = kErrNotSupported;
    return nullptr;
}

} // namespace mod_motor::hw
