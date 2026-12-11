#pragma once

namespace target_stm32h723 {

// Initializes WeAct MiniSTM32H723 user LED (PE3, active-high) and Key K1 (PC13, active-high).
void boardIoInit() noexcept;

void ledSet(bool on) noexcept;
bool keyPressed() noexcept;

}  // namespace target_stm32h723
