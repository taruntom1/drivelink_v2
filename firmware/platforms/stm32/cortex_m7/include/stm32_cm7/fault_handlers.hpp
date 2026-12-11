#pragma once

#include <cstdint>

#include "stm32_boot/handoff.hpp"

namespace stm32_cm7 {

// Register the SRAM4 handoff block and ECC flush slot used by fault handlers,
// and enable MemManage, BusFault, and UsageFault in SCB->SHCSR.
void configureFaultHandlers(
    volatile stm32_boot::HandoffBlock* handoff,
    volatile uint32_t* ecc_flush_word);

}  // namespace stm32_cm7

extern "C" [[noreturn]] void drivelinkStm32FaultHandler(
    const uint32_t* stacked_frame,
    uint32_t reason_raw,
    uint32_t exc_return);
