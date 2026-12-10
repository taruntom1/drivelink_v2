#pragma once

#include <array>
#include <cstdint>

#include "core_os/types.hpp"

namespace core_os {

struct DeviceIdentity {
    std::array<uint8_t, 16> id{};
    uint8_t id_size = 0;
    const char* firmware_version = "";
    std::array<char, 17> build_id{};
    Err error = kOk;
};

/// Platform-owned identity, valid for the lifetime of the running image.
const DeviceIdentity& deviceIdentity();

} // namespace core_os
