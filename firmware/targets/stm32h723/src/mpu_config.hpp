#pragma once

namespace target_stm32h723 {

// Configure all hardware-implemented Cortex-M7 MPU regions for STM32H723VG from
// the single-source memory map, and enable I-cache and D-cache.
void initMpuAndCaches() noexcept;

}  // namespace target_stm32h723
