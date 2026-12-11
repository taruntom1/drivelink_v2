#pragma once

#include <cstdint>

namespace stm32_cm7 {

// Disables interrupts, stops SysTick, clears NVIC enable/pending state,
// disables I/D caches and MPU if active, sets VTOR + MSP, and branches to the
// target vector table's reset handler.
[[noreturn]] void jumpToVectorTable(uint32_t vector_base);

}  // namespace stm32_cm7
