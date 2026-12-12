#pragma once

#include "drivelink/link.hpp"

namespace target_stm32h723 {

// One controller owns USB for the lifetime of the running image.
std::unique_ptr<drivelink::link::ByteTransport> startUsbCdc();
uint32_t usbStackFreeBytes();

} // namespace target_stm32h723
