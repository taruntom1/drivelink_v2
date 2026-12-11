#include "startup_init.hpp"

#include <cstdint>

#include "stm32h7xx.h"
#include "stm32h7xx_ll_bus.h"

extern "C" {
extern uint32_t _si_dma_data;
extern uint32_t _s_dma_data;
extern uint32_t _e_dma_data;
extern uint32_t _s_dma_bss;
extern uint32_t _e_dma_bss;
extern uint32_t _s_axisram_bss;
extern uint32_t _e_axisram_bss;
}

namespace target_stm32h723 {

void initExtendedBss() noexcept {
    LL_AHB2_GRP1_EnableClock(LL_AHB2_GRP1_PERIPH_D2SRAM1 | LL_AHB2_GRP1_PERIPH_D2SRAM2);
    __DSB();

    const uint32_t* src = &_si_dma_data;
    for (uint32_t* dst = &_s_dma_data; dst < &_e_dma_data; ++dst, ++src) {
        *dst = *src;
    }

    for (uint32_t* dst = &_s_dma_bss; dst < &_e_dma_bss; ++dst) {
        *dst = 0u;
    }

    for (uint32_t* dst = &_s_axisram_bss; dst < &_e_axisram_bss; ++dst) {
        *dst = 0u;
    }
    __DSB();
}

}  // namespace target_stm32h723

extern "C" void drivelinkH723InitExtendedBss(void) {
    target_stm32h723::initExtendedBss();
}
