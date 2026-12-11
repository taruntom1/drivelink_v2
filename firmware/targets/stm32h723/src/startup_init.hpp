#pragma once

namespace target_stm32h723 {

// Copies .dma_data from flash into D2 SRAM1/2 and zeroes .dma_bss and .axisram_bss.
// Called from app_startup.s Reset_Handler before __libc_init_array.
void initExtendedBss() noexcept;

}  // namespace target_stm32h723

extern "C" void drivelinkH723InitExtendedBss(void);
