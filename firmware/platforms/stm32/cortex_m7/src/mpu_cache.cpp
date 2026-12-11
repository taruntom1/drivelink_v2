#include "stm32_cm7/mpu_cache.hpp"

#include "stm32h7xx.h"

namespace stm32_cm7 {

void initMpuAndCaches() {
    ARM_MPU_Disable();

    // Region 0: 4 GB background, No-Access and Execute-Never.
    // Stops speculative fetches/reads into uninitialized external memory (e.g.
    // OCTOSPI at 0x90000000) and catches DTCM stack underflow below 0x20000000.
    ARM_MPU_SetRegionEx(
        0U,
        0x00000000UL,
        ARM_MPU_RASR_EX(1U, ARM_MPU_AP_NONE, ARM_MPU_ACCESS_ORDERED, 0x00U, ARM_MPU_REGION_SIZE_4GB));

    // Region 1: Internal Flash (0x08000000, 1 MB), Read-Only, Executable, Normal WBWA.
    ARM_MPU_SetRegionEx(
        1U,
        0x08000000UL,
        ARM_MPU_RASR_EX(
            0U,
            ARM_MPU_AP_RO,
            ARM_MPU_ACCESS_NORMAL(ARM_MPU_CACHEP_WB_WRA, ARM_MPU_CACHEP_WB_WRA, 0U),
            0x00U,
            ARM_MPU_REGION_SIZE_1MB));

    // Region 2: DTCM (0x20000000, 128 KB), Read/Write, Execute-Never, Normal Non-Cacheable.
    ARM_MPU_SetRegionEx(
        2U,
        0x20000000UL,
        ARM_MPU_RASR_EX(1U, ARM_MPU_AP_FULL, ARM_MPU_ACCESS_(1U, 0U, 0U, 0U), 0x00U, ARM_MPU_REGION_SIZE_128KB));

    // Region 3: AXI SRAM (0x24000000, 320 KB via 512 KB with top 3/8 subregions disabled = 0xE0),
    // Read/Write, Execute-Never, Normal WBWA.
    ARM_MPU_SetRegionEx(
        3U,
        0x24000000UL,
        ARM_MPU_RASR_EX(
            1U,
            ARM_MPU_AP_FULL,
            ARM_MPU_ACCESS_NORMAL(ARM_MPU_CACHEP_WB_WRA, ARM_MPU_CACHEP_WB_WRA, 0U),
            0xE0U,
            ARM_MPU_REGION_SIZE_512KB));

    // Region 4: D2 SRAM1+SRAM2 (0x30000000, 32 KB), Read/Write, Execute-Never,
    // Normal Non-Cacheable (TEX=1, C=0, B=0, S=0) for DMA buffers.
    ARM_MPU_SetRegionEx(
        4U,
        0x30000000UL,
        ARM_MPU_RASR_EX(1U, ARM_MPU_AP_FULL, ARM_MPU_ACCESS_(1U, 0U, 0U, 0U), 0x00U, ARM_MPU_REGION_SIZE_32KB));

    // Region 5: D3 SRAM4 (0x38000000, all 16 KB), Read/Write, Execute-Never,
    // Normal Non-Cacheable (first 4 KB loader-app handoff, remaining 12 KB BDMA).
    ARM_MPU_SetRegionEx(
        5U,
        0x38000000UL,
        ARM_MPU_RASR_EX(1U, ARM_MPU_AP_FULL, ARM_MPU_ACCESS_(1U, 0U, 0U, 0U), 0x00U, ARM_MPU_REGION_SIZE_16KB));

    // Region 6: Peripherals (0x40000000, 512 MB), Read/Write, Execute-Never, Shareable Device.
    ARM_MPU_SetRegionEx(
        6U,
        0x40000000UL,
        ARM_MPU_RASR_EX(1U, ARM_MPU_AP_FULL, ARM_MPU_ACCESS_DEVICE(1U), 0x00U, ARM_MPU_REGION_SIZE_512MB));

    // Region 7: Null-pointer guard (0x00000000, 32 B), No-Access, Execute-Never.
    // Prevents silent writes to ITCM address 0 (including if ITCM is mapped later).
    ARM_MPU_SetRegionEx(
        7U,
        0x00000000UL,
        ARM_MPU_RASR_EX(1U, ARM_MPU_AP_NONE, ARM_MPU_ACCESS_ORDERED, 0x00U, ARM_MPU_REGION_SIZE_32B));

    ARM_MPU_Enable(MPU_CTRL_PRIVDEFENA_Msk);

    SCB_EnableICache();
    SCB_EnableDCache();
}

}  // namespace stm32_cm7
