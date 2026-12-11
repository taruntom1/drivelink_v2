#include "stm32_cm7/rom_jump.hpp"

#include "stm32_cm7/mpu_cache.hpp"
#include "stm32h7xx.h"

namespace stm32_cm7 {

[[noreturn]] void jumpToVectorTable(uint32_t vector_base) {
    __disable_irq();

    SysTick->CTRL = 0u;
    SysTick->LOAD = 0u;
    SysTick->VAL = 0u;
    SCB->ICSR = SCB_ICSR_PENDSTCLR_Msk | SCB_ICSR_PENDSVCLR_Msk;

    for (uint32_t i = 0u; i < (sizeof(NVIC->ICER) / sizeof(NVIC->ICER[0])); ++i) {
        NVIC->ICER[i] = 0xFFFFFFFFu;
        NVIC->ICPR[i] = 0xFFFFFFFFu;
    }

    SCB->SHCSR &=
        ~(SCB_SHCSR_MEMFAULTENA_Msk | SCB_SHCSR_BUSFAULTENA_Msk | SCB_SHCSR_USGFAULTENA_Msk);
    SCB->CFSR = SCB->CFSR;
    SCB->HFSR = SCB->HFSR;

    if ((SCB->CCR & SCB_CCR_DC_Msk) != 0u) {
        SCB_CleanInvalidateDCache();
        SCB_DisableDCache();
    }
    if ((SCB->CCR & SCB_CCR_IC_Msk) != 0u) {
        SCB_DisableICache();
    }
    disableAllMpuRegions();

    const auto* table = reinterpret_cast<const uint32_t*>(vector_base);
    const uint32_t target_sp = table[0];
    const uint32_t target_pc = table[1];

    SCB->VTOR = vector_base;
    __DSB();
    __ISB();

    // Update CONTROL (clears SPSEL & FPCA), BASEPRI, MSP, enable IRQs, and branch
    // without returning to the C++ stack frame after MSP changes.
    uint32_t zero = 0u;
    __asm volatile(
        "msr control, %[z] \n"
        "isb               \n"
        "msr basepri, %[z] \n"
        "msr msp, %[sp]    \n"
        "isb               \n"
        "cpsie i           \n"
        "bx %[pc]          \n"
        :
        : [z] "r"(zero), [sp] "r"(target_sp), [pc] "r"(target_pc)
        : "memory");
    __builtin_unreachable();
}

}  // namespace stm32_cm7
