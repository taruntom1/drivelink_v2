#pragma once

#include <cstddef>
#include <cstdint>

namespace stm32_cm7 {

struct MpuRegionConfig {
    uint8_t index;
    uint32_t base_address;
    uint32_t rasr;
};

// Clear every hardware-implemented MPU region (MPU->TYPE.DREGION) and disable the MPU.
void disableAllMpuRegions();

// Disable MPU, clear all hardware-implemented regions, apply the target-supplied
// region table, enable MPU with PRIVDEFENA, and enable I-cache and D-cache.
void initMpuAndCaches(const MpuRegionConfig* regions, size_t count);

}  // namespace stm32_cm7
