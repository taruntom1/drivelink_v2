#include "drivelink/hwcaps/gen/boards.hpp"
#include "drivelink/protocol/app_descriptor.hpp"

namespace {
namespace hw = drivelink::hwcaps;
namespace protocol = drivelink::protocol;

constexpr auto descriptorPlaceholder()
{
    std::array<uint8_t, protocol::kAppDescriptorBytes> bytes{};
    std::ranges::copy(protocol::kAppMagic, bytes.begin());
    bytes[8] = protocol::kAppDescriptorVersion;
    bytes[9] = static_cast<uint8_t>(hw::McuKind::Esp32s3);
    constexpr auto board = static_cast<uint16_t>(hw::BoardId::Esp32s3Devkit);
    bytes[10] = static_cast<uint8_t>(board);
    bytes[11] = static_cast<uint8_t>(board >> 8);
    for (size_t i = 0; i < 4; ++i) {
        bytes[12 + i] = static_cast<uint8_t>(hw::kBoardEsp32s3DevkitHash >> (8 * i));
    }
    return bytes;
}
}

// ESP-IDF puts this immediately after esp_app_desc_t in the first image segment.
// stamp_app_descriptor.py fills the version and ELF-derived fields in the .bin.
extern "C" constinit const auto drivelink_app_descriptor __attribute__((section(".rodata_custom_desc"))) =
    descriptorPlaceholder();
