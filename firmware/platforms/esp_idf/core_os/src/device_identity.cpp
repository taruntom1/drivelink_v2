#include "core_os/device_identity.hpp"

#include "app_descriptor_idf.hpp"
#include "esp_mac.h"
#include "esp_ota_ops.h"

namespace core_os {

const DeviceIdentity& deviceIdentity()
{
    static const auto identity = [] {
        DeviceIdentity result;
        result.error = esp_efuse_mac_get_default(result.id.data());
        result.id_size = 6;
        static drivelink::protocol::AppDescriptor descriptor;
        if (!readS3AppDescriptor(esp_ota_get_running_partition(), *esp_app_get_description(), descriptor)) {
            if (result.error == kOk) { result.error = ESP_ERR_INVALID_STATE; }
            return result;
        }
        result.firmware_version = descriptor.version.data();
        constexpr char hex[] = "0123456789abcdef";
        for (size_t i = 0; i < 8; ++i) {
            const auto byte = descriptor.build_id[i];
            result.build_id[2 * i] = hex[byte >> 4];
            result.build_id[2 * i + 1] = hex[byte & 15];
        }
        return result;
    }();
    return identity;
}

} // namespace core_os
