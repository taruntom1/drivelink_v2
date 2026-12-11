#include "board_io.hpp"

#include "stm32h7xx.h"
#include "stm32h7xx_ll_bus.h"
#include "stm32h7xx_ll_gpio.h"

namespace target_stm32h723 {

void boardIoInit() noexcept {
    LL_AHB4_GRP1_EnableClock(LL_AHB4_GRP1_PERIPH_GPIOC | LL_AHB4_GRP1_PERIPH_GPIOE);
    // Read-back per RM0468 bus-clock enable delay rule.
    (void)RCC->AHB4ENR;

    // PE3: active-high user LED, push-pull output, initially off.
    LL_GPIO_ResetOutputPin(GPIOE, LL_GPIO_PIN_3);
    LL_GPIO_SetPinMode(GPIOE, LL_GPIO_PIN_3, LL_GPIO_MODE_OUTPUT);
    LL_GPIO_SetPinOutputType(GPIOE, LL_GPIO_PIN_3, LL_GPIO_OUTPUT_PUSHPULL);
    LL_GPIO_SetPinSpeed(GPIOE, LL_GPIO_PIN_3, LL_GPIO_SPEED_FREQ_LOW);
    LL_GPIO_SetPinPull(GPIOE, LL_GPIO_PIN_3, LL_GPIO_PULL_NO);

    // PC13: active-high key K1 with internal pull-down (hardware RC debounce + push-to-3V3).
    LL_GPIO_SetPinMode(GPIOC, LL_GPIO_PIN_13, LL_GPIO_MODE_INPUT);
    LL_GPIO_SetPinPull(GPIOC, LL_GPIO_PIN_13, LL_GPIO_PULL_DOWN);
}

void ledSet(bool on) noexcept {
    if (on) {
        LL_GPIO_SetOutputPin(GPIOE, LL_GPIO_PIN_3);
    } else {
        LL_GPIO_ResetOutputPin(GPIOE, LL_GPIO_PIN_3);
    }
}

bool keyPressed() noexcept {
    return LL_GPIO_IsInputPinSet(GPIOC, LL_GPIO_PIN_13) != 0u;
}

}  // namespace target_stm32h723
