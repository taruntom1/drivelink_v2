#pragma once

#include "drivelink/protocol/gen/registry.hpp"
#include "esp_err.h"

namespace diag {

inline drivelink::protocol::defs::ErrorCategory errorCategory(esp_err_t error)
{
    using Category = drivelink::protocol::defs::ErrorCategory;
    switch (error) {
    case ESP_OK: return Category::Ok;
    case ESP_ERR_NO_MEM: return Category::NoMem;
    case ESP_ERR_INVALID_ARG: return Category::InvalidArg;
    case ESP_ERR_INVALID_STATE: return Category::InvalidState;
    case ESP_ERR_TIMEOUT: return Category::Timeout;
    case ESP_ERR_NOT_FINISHED: return Category::Busy;
    case ESP_ERR_NOT_FOUND: return Category::NotFound;
    case ESP_ERR_NOT_SUPPORTED: return Category::NotSupported;
    case ESP_ERR_INVALID_RESPONSE:
    case ESP_ERR_INVALID_CRC: return Category::Io;
    default: return Category::Fail;
    }
}

} // namespace diag
