#include "core_os/device_identity.hpp"

#include "esp_app_desc.h"
#include "esp_mac.h"

namespace core_os {

const DeviceIdentity& deviceIdentity()
{
    static const auto identity = [] {
        DeviceIdentity result;
        result.error = esp_efuse_mac_get_default(result.id.data());
        result.id_size = 6;
        const auto* description = esp_app_get_description();
        result.firmware_version = description->version;
        constexpr char hex[] = "0123456789abcdef";
        for (size_t i = 0; i < 8; ++i) {
            const auto byte = description->app_elf_sha256[i];
            result.build_id[2 * i] = hex[byte >> 4];
            result.build_id[2 * i + 1] = hex[byte & 15];
        }
        return result;
    }();
    return identity;
}

} // namespace core_os
