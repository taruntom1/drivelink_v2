#include "stm32_cm7/fault_handlers.hpp"

#include "stm32_cm7/sram_retention.hpp"
#include "stm32h7xx.h"

namespace stm32_cm7 {
namespace {

constexpr uint32_t kFaultHandlersArmedMagic = 0x464C5431u;  // "FLT1"
uint32_t g_fault_magic = 0u;
volatile stm32_boot::HandoffBlock* g_fault_handoff = nullptr;
volatile uint32_t* g_fault_flush_word = nullptr;

}  // namespace

void configureFaultHandlers(
    volatile stm32_boot::HandoffBlock* handoff,
    volatile uint32_t* ecc_flush_word) {
    g_fault_handoff = handoff;
    g_fault_flush_word = ecc_flush_word;
    __DMB();
    g_fault_magic = kFaultHandlersArmedMagic;
    SCB->SHCSR |= (SCB_SHCSR_MEMFAULTENA_Msk | SCB_SHCSR_BUSFAULTENA_Msk | SCB_SHCSR_USGFAULTENA_Msk);
    __DSB();
    __ISB();
}

}  // namespace stm32_cm7

extern "C" {

[[noreturn]] void drivelinkStm32FaultHandler(
    const uint32_t* stacked_frame,
    uint32_t reason_raw,
    uint32_t exc_return) {
    __disable_irq();
    if (stm32_cm7::g_fault_magic == stm32_cm7::kFaultHandlersArmedMagic &&
        stm32_cm7::g_fault_handoff != nullptr) {
        stm32_boot::HandoffBlock raw{};
        stm32_boot::copyHandoffFromVolatile(*stm32_cm7::g_fault_handoff, raw);
        stm32_boot::HandoffBlock block{};
        if (!stm32_boot::decodeHandoff(raw, block)) {
            stm32_boot::initEmptyHandoff(block, 0u);
        }

        const uint32_t cfsr = SCB->CFSR;
        const bool stack_push_failed =
            (cfsr & (SCB_CFSR_MSTKERR_Msk | SCB_CFSR_STKERR_Msk)) != 0u;

        stm32_boot::CrashInfo info{};
        info.reason = static_cast<stm32_boot::CrashReason>(reason_raw);
        if (stacked_frame != nullptr && !stack_push_failed) {
            info.lr = stacked_frame[5];
            info.pc = stacked_frame[6];
            info.psr = stacked_frame[7];
            info.sp = stm32_boot::computeUnstackedSp(
                reinterpret_cast<uint32_t>(stacked_frame), exc_return, info.psr);
        } else if (stacked_frame != nullptr) {
            info.sp = reinterpret_cast<uint32_t>(stacked_frame);
        }
        info.cfsr = cfsr;
        info.hfsr = SCB->HFSR;
        info.mmfar = SCB->MMFAR;
        info.bfar = SCB->BFAR;
        info.extra = SCB->ICSR & SCB_ICSR_VECTACTIVE_Msk;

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
        "mov r2, lr              \n"
        "b drivelinkStm32FaultHandler \n");
}

__attribute__((naked)) void MemManage_Handler(void) {
    __asm volatile(
        "tst lr, #4              \n"
        "ite eq                  \n"
        "mrseq r0, msp           \n"
        "mrsne r0, psp           \n"
        "mov r1, #2              \n"
        "mov r2, lr              \n"
        "b drivelinkStm32FaultHandler \n");
}

__attribute__((naked)) void BusFault_Handler(void) {
    __asm volatile(
        "tst lr, #4              \n"
        "ite eq                  \n"
        "mrseq r0, msp           \n"
        "mrsne r0, psp           \n"
        "mov r1, #3              \n"
        "mov r2, lr              \n"
        "b drivelinkStm32FaultHandler \n");
}

__attribute__((naked)) void UsageFault_Handler(void) {
    __asm volatile(
        "tst lr, #4              \n"
        "ite eq                  \n"
        "mrseq r0, msp           \n"
        "mrsne r0, psp           \n"
        "mov r1, #4              \n"
        "mov r2, lr              \n"
        "b drivelinkStm32FaultHandler \n");
}

__attribute__((naked)) void NMI_Handler(void) {
    __asm volatile(
        "tst lr, #4              \n"
        "ite eq                  \n"
        "mrseq r0, msp           \n"
        "mrsne r0, psp           \n"
        "mov r1, #8              \n"
        "mov r2, lr              \n"
        "b drivelinkStm32FaultHandler \n");
}

__attribute__((naked)) void Default_Handler(void) {
    __asm volatile(
        "tst lr, #4              \n"
        "ite eq                  \n"
        "mrseq r0, msp           \n"
        "mrsne r0, psp           \n"
        "mov r1, #8              \n"
        "mov r2, lr              \n"
        "b drivelinkStm32FaultHandler \n");
}

}  // extern "C"
