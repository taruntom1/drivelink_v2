#include "core_os/device_identity.hpp"

#include "stm32h7xx.h"

const core_os::DeviceIdentity& core_os::deviceIdentity()
{
    // Startup owns the first call, before USB can request its serial string.
    static const auto identity = [] {
        DeviceIdentity out;
        out.id_size = 12;
        out.firmware_version = DRIVELINK_H723_VERSION;
        const auto* uid = reinterpret_cast<const volatile uint8_t*>(UID_BASE);
        for (std::size_t i = 0; i < out.id_size; ++i) {
            out.id[i] = uid[i];
        }
        return out;
    }();
    return identity;
}
