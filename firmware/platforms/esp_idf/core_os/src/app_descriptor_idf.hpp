#pragma once

#include "drivelink/protocol/app_descriptor.hpp"
#include "esp_app_desc.h"
#include "esp_app_format.h"
#include "esp_partition.h"

namespace core_os {

inline bool readS3AppDescriptor(const esp_partition_t *partition,
                               const esp_app_desc_t &esp_desc,
                               drivelink::protocol::AppDescriptor &out)
{
    namespace protocol = drivelink::protocol;
    constexpr auto offset = sizeof(esp_image_header_t) + sizeof(esp_image_segment_header_t) + sizeof(esp_app_desc_t);
    std::array<uint8_t, protocol::kAppDescriptorBytes> bytes{};
    return partition && esp_partition_read(partition, offset, bytes.data(), bytes.size()) == ESP_OK &&
        protocol::readAppDescriptor(bytes, out) && std::ranges::equal(out.elf_sha256, esp_desc.app_elf_sha256);
}

} // namespace core_os
