#include "stm32_cm7/mpu_cache.hpp"

#include "stm32h7xx.h"

namespace stm32_cm7 {

void disableAllMpuRegions() {
    ARM_MPU_Disable();
    const uint32_t num_regions = (MPU->TYPE & MPU_TYPE_DREGION_Msk) >> MPU_TYPE_DREGION_Pos;
    for (uint32_t r = 0u; r < num_regions; ++r) {
        ARM_MPU_ClrRegion(r);
    }
}

void initMpuAndCaches(const MpuRegionConfig* regions, size_t count) {
    disableAllMpuRegions();

    const uint32_t num_regions = (MPU->TYPE & MPU_TYPE_DREGION_Msk) >> MPU_TYPE_DREGION_Pos;
    if (regions != nullptr) {
        for (size_t i = 0u; i < count; ++i) {
            if (regions[i].index < num_regions) {
                ARM_MPU_SetRegionEx(
                    regions[i].index, regions[i].base_address, regions[i].rasr);
            }
        }
    }

    ARM_MPU_Enable(MPU_CTRL_PRIVDEFENA_Msk);

    SCB_EnableICache();
    SCB_EnableDCache();
}

}  // namespace stm32_cm7
