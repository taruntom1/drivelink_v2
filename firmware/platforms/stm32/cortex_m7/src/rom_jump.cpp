#include "stm32_cm7/rom_jump.hpp"

#include "stm32h7xx.h"

namespace stm32_cm7 {

[[noreturn]] void jumpToVectorTable(uint32_t vector_base) {
    __disable_irq();

    SysTick->CTRL = 0u;
    SysTick->LOAD = 0u;
    SysTick->VAL = 0u;

    for (uint32_t i = 0u; i < (sizeof(NVIC->ICER) / sizeof(NVIC->ICER[0])); ++i) {
        NVIC->ICER[i] = 0xFFFFFFFFu;
        NVIC->ICPR[i] = 0xFFFFFFFFu;
    }

    if ((SCB->CCR & SCB_CCR_DC_Msk) != 0u) {
        SCB_CleanInvalidateDCache();
        SCB_DisableDCache();
    }
    if ((SCB->CCR & SCB_CCR_IC_Msk) != 0u) {
        SCB_DisableICache();
    }
    if ((MPU->CTRL & MPU_CTRL_ENABLE_Msk) != 0u) {
        ARM_MPU_Disable();
    }

    const auto* table = reinterpret_cast<const uint32_t*>(vector_base);
    const uint32_t target_sp = table[0];
    const uint32_t target_pc = table[1];

    SCB->VTOR = vector_base;
    __DSB();
    __ISB();

    __set_MSP(target_sp);
    __set_CONTROL(0u);
    __set_BASEPRI(0u);
    __ISB();
    __enable_irq();

    using EntryFn = void (*)(void);
    const auto entry = reinterpret_cast<EntryFn>(target_pc);
    entry();
    for (;;) {
    }
}

}  // namespace stm32_cm7
