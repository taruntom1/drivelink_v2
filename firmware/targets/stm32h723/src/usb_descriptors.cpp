#include "tusb.h"

#include <array>
#include <string_view>

#include "core_os/device_identity.hpp"
#include "usb_identity.h"

namespace {

constexpr tusb_desc_device_t kDevice{
    .bLength = sizeof(tusb_desc_device_t),
    .bDescriptorType = TUSB_DESC_DEVICE,
    .bcdUSB = 0x0200,
    .bDeviceClass = TUSB_CLASS_MISC,
    .bDeviceSubClass = MISC_SUBCLASS_COMMON,
    .bDeviceProtocol = MISC_PROTOCOL_IAD,
    .bMaxPacketSize0 = CFG_TUD_ENDPOINT0_SIZE,
    .idVendor = DRIVELINK_H723_USB_VID,
    .idProduct = DRIVELINK_H723_USB_PID,
    .bcdDevice = 0x0100,
    .iManufacturer = 1,
    .iProduct = 2,
    .iSerialNumber = 3,
    .bNumConfigurations = 1,
};

constexpr uint8_t kConfig[]{
    TUD_CONFIG_DESCRIPTOR(1, 2, 0, TUD_CONFIG_DESC_LEN + TUD_CDC_DESC_LEN, 0, 100),
    TUD_CDC_DESCRIPTOR(0, 0, 0x81, 8, 0x02, 0x82, 64),
};
std::array<uint16_t, 33> string_desc{};

} // namespace

extern "C" const uint8_t* tud_descriptor_device_cb()
{
    return reinterpret_cast<const uint8_t*>(&kDevice);
}

extern "C" const uint8_t* tud_descriptor_configuration_cb(uint8_t index)
{
    return index == 0 ? kConfig : nullptr;
}

extern "C" const uint16_t* tud_descriptor_string_cb(uint8_t index, uint16_t language)
{
    size_t length = 0;
    if (index == 0) {
        string_desc[1] = 0x0409;
        length = 1;
    } else if (language == 0x0409 && (index == 1 || index == 2)) {
        const std::string_view name = index == 1 ? "DriveLink" : "DriveLink WeAct MiniSTM32H723";
        for (char ch : name) {
            string_desc[++length] = static_cast<uint16_t>(ch);
        }
    } else if (language == 0x0409 && index == 3) {
        constexpr std::string_view digits = "0123456789abcdef";
        const auto& identity = core_os::deviceIdentity();
        for (size_t i = 0; i < identity.id_size; ++i) {
            const auto byte = identity.id[i];
            string_desc[++length] = digits[byte >> 4];
            string_desc[++length] = digits[byte & 0x0f];
        }
    } else {
        return nullptr;
    }
    string_desc[0] = (TUSB_DESC_STRING << 8) | static_cast<uint16_t>(2 * (length + 1));
    return string_desc.data();
}
