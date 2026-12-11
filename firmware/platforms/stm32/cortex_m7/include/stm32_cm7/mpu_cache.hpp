#pragma once

namespace stm32_cm7 {

// Configure the 8-region STM32H723 MPU map and enable I-cache and D-cache.
// Must run before any DMA or cached SRAM access.
void initMpuAndCaches();

}  // namespace stm32_cm7
