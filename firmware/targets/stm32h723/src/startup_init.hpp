#pragma once

namespace target_stm32h723 {

// Copies .dma_data from flash into D2 SRAM1/2 and zeroes .dma_bss and .axisram_bss.
// Must run after SystemInit() / D2 SRAM clock enable and before C++ constructors or main().
void initExtendedBss() noexcept;

}  // namespace target_stm32h723
