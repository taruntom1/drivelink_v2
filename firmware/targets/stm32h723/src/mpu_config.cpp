#include "mpu_config.hpp"

#include "stm32_cm7/mpu_cache.hpp"
#include "stm32h7xx.h"
#include "target/memory_map.hpp"

namespace target_stm32h723 {
namespace {

static_assert(mem::kItcmOrigin == 0x00000000u);
static_assert(mem::kLoaderFlashOrigin == 0x08000000u);
static_assert(mem::kLoaderFlashOrigin + mem::kLoaderFlashSize == mem::kAppFlashOrigin);
static_assert(mem::kLoaderFlashSize + mem::kAppFlashSize == 1024u * 1024u);
static_assert(mem::kDtcmSize == 128u * 1024u);
static_assert(mem::kAxisramSize == 320u * 1024u);
static_assert(mem::kD2DmaSize == 32u * 1024u);
static_assert(mem::kSram4RetOrigin + mem::kSram4RetSize == mem::kSram4BdmaOrigin);
static_assert(mem::kSram4RetSize + mem::kSram4BdmaSize == 16u * 1024u);

const stm32_cm7::MpuRegionConfig kH723MpuRegions[] = {
    // Region 0: 4 GB background, No-Access and Execute-Never.
    // Stops speculative fetches/reads into uninitialized external memory (e.g.
    // OCTOSPI at 0x90000000) and stops DTCM stack overflow accesses below 0x20000000.
    {
        0u,
        0x00000000UL,
        ARM_MPU_RASR_EX(
            1U, ARM_MPU_AP_NONE, ARM_MPU_ACCESS_ORDERED, 0x00U, ARM_MPU_REGION_SIZE_4GB),
    },
    // Region 1: Internal Flash (1 MB), Read-Only, Executable, Normal WBWA.
    {
        1u,
        mem::kLoaderFlashOrigin,
        ARM_MPU_RASR_EX(
            0U,
            ARM_MPU_AP_RO,
            ARM_MPU_ACCESS_NORMAL(ARM_MPU_CACHEP_WB_WRA, ARM_MPU_CACHEP_WB_WRA, 0U),
            0x00U,
            ARM_MPU_REGION_SIZE_1MB),
    },
    // Region 2: DTCM (128 KB), Read/Write, Execute-Never, Normal Non-Cacheable.
    {
        2u,
        mem::kDtcmOrigin,
        ARM_MPU_RASR_EX(
            1U, ARM_MPU_AP_FULL, ARM_MPU_ACCESS_(1U, 0U, 0U, 0U), 0x00U, ARM_MPU_REGION_SIZE_128KB),
    },
    // Region 3: AXI SRAM (320 KB via 512 KB with top 3/8 subregions disabled = 0xE0),
    // Read/Write, Execute-Never, Normal WBWA.
    {
        3u,
        mem::kAxisramOrigin,
        ARM_MPU_RASR_EX(
            1U,
            ARM_MPU_AP_FULL,
            ARM_MPU_ACCESS_NORMAL(ARM_MPU_CACHEP_WB_WRA, ARM_MPU_CACHEP_WB_WRA, 0U),
            0xE0U,
            ARM_MPU_REGION_SIZE_512KB),
    },
    // Region 4: D2 SRAM1+SRAM2 (32 KB), Read/Write, Execute-Never,
    // Normal Non-Cacheable (TEX=1, C=0, B=0, S=0) for DMA buffers.
    {
        4u,
        mem::kD2DmaOrigin,
        ARM_MPU_RASR_EX(
            1U, ARM_MPU_AP_FULL, ARM_MPU_ACCESS_(1U, 0U, 0U, 0U), 0x00U, ARM_MPU_REGION_SIZE_32KB),
    },
    // Region 5: Full D3 SRAM4 (16 KB), Read/Write, Execute-Never, Normal Non-Cacheable.
    {
        5u,
        mem::kSram4RetOrigin,
        ARM_MPU_RASR_EX(
            1U, ARM_MPU_AP_FULL, ARM_MPU_ACCESS_(1U, 0U, 0U, 0U), 0x00U, ARM_MPU_REGION_SIZE_16KB),
    },
    // Region 6: Peripherals (512 MB), Read/Write, Execute-Never, Shareable Device.
    {
        6u,
        0x40000000UL,
        ARM_MPU_RASR_EX(
            1U, ARM_MPU_AP_FULL, ARM_MPU_ACCESS_DEVICE(1U), 0x00U, ARM_MPU_REGION_SIZE_512MB),
    },
    // Region 7: the 96-bit device UID in system memory, read only and XN.
    {
        7u,
        UID_BASE,
        ARM_MPU_RASR_EX(
            1U, ARM_MPU_AP_RO, ARM_MPU_ACCESS_ORDERED, 0x00U, ARM_MPU_REGION_SIZE_32B),
    },
    // Region 15 (highest on H723): Null-pointer guard (0x00000000, 32 B), No-Access,
    // Execute-Never. Placed in region 15 so lower-numbered ITCM/memory regions cannot override it.
    {
        15u,
        mem::kItcmOrigin,
        ARM_MPU_RASR_EX(
            1U, ARM_MPU_AP_NONE, ARM_MPU_ACCESS_ORDERED, 0x00U, ARM_MPU_REGION_SIZE_32B),
    },
};

}  // namespace

void initMpuAndCaches() noexcept {
    stm32_cm7::initMpuAndCaches(
        kH723MpuRegions, sizeof(kH723MpuRegions) / sizeof(kH723MpuRegions[0]));
}

}  // namespace target_stm32h723
