#include "stm32_cm7/fault_handlers.hpp"

#include "stm32_cm7/sram_retention.hpp"
#include "stm32h7xx.h"

namespace stm32_cm7 {
namespace {

volatile stm32_boot::HandoffBlock* g_fault_handoff = nullptr;
volatile uint32_t* g_fault_flush_word = nullptr;

}  // namespace

void configureFaultHandlers(
    volatile stm32_boot::HandoffBlock* handoff,
    volatile uint32_t* ecc_flush_word) {
    g_fault_handoff = handoff;
    g_fault_flush_word = ecc_flush_word;
    SCB->SHCSR |= (SCB_SHCSR_MEMFAULTENA_Msk | SCB_SHCSR_BUSFAULTENA_Msk | SCB_SHCSR_USGFAULTENA_Msk);
    __DSB();
    __ISB();
}

}  // namespace stm32_cm7

extern "C" {

void drivelinkStm32FaultHandler(const uint32_t* stacked_frame, uint32_t reason_raw) {
    __disable_irq();
    if (stm32_cm7::g_fault_handoff != nullptr) {
        stm32_boot::HandoffBlock raw{};
        stm32_boot::copyHandoffFromVolatile(*stm32_cm7::g_fault_handoff, raw);
        stm32_boot::HandoffBlock block{};
        if (!stm32_boot::decodeHandoff(raw, block)) {
            stm32_boot::initEmptyHandoff(block, 0u);
        }

        stm32_boot::CrashInfo info{};
        info.reason = static_cast<stm32_boot::CrashReason>(reason_raw);
        if (stacked_frame != nullptr) {
            info.lr = stacked_frame[5];
            info.pc = stacked_frame[6];
            info.psr = stacked_frame[7];
            info.sp = reinterpret_cast<uint32_t>(stacked_frame) + 32u;
        }
        info.cfsr = SCB->CFSR;
        info.hfsr = SCB->HFSR;
        info.mmfar = SCB->MMFAR;
        info.bfar = SCB->BFAR;
        info.extra = 0u;

        stm32_boot::recordCrash(block, info);
        stm32_cm7::writeHandoffBlock(
            *stm32_cm7::g_fault_handoff, block, stm32_cm7::g_fault_flush_word);
    }
    NVIC_SystemReset();
    for (;;) {
    }
}

__attribute__((naked)) void HardFault_Handler(void) {
    __asm volatile(
        "tst lr, #4              \n"
        "ite eq                  \n"
        "mrseq r0, msp           \n"
        "mrsne r0, psp           \n"
        "mov r1, #1              \n"
        "b drivelinkStm32FaultHandler \n");
}

__attribute__((naked)) void MemManage_Handler(void) {
    __asm volatile(
        "tst lr, #4              \n"
        "ite eq                  \n"
        "mrseq r0, msp           \n"
        "mrsne r0, psp           \n"
        "mov r1, #2              \n"
        "b drivelinkStm32FaultHandler \n");
}

__attribute__((naked)) void BusFault_Handler(void) {
    __asm volatile(
        "tst lr, #4              \n"
        "ite eq                  \n"
        "mrseq r0, msp           \n"
        "mrsne r0, psp           \n"
        "mov r1, #3              \n"
        "b drivelinkStm32FaultHandler \n");
}

__attribute__((naked)) void UsageFault_Handler(void) {
    __asm volatile(
        "tst lr, #4              \n"
        "ite eq                  \n"
        "mrseq r0, msp           \n"
        "mrsne r0, psp           \n"
        "mov r1, #4              \n"
        "b drivelinkStm32FaultHandler \n");
}

}  // extern "C"
