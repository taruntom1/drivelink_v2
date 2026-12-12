#pragma once

#include <cstdint>

namespace stm32_core_os {

// Start TIM6 at 1 MHz. The target supplies its verified kernel clock.
bool startClock(uint32_t timer_hz);

} // namespace stm32_core_os
