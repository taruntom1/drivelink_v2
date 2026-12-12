#include "stm32_core_os/clock.hpp"

#include "core_os/clock.hpp"
#include "stm32_boot/timer_sample.hpp"
#include "stm32h7xx.h"
#include "stm32h7xx_ll_bus.h"

namespace {
volatile uint32_t wraps = 0;
}

bool stm32_core_os::startClock(uint32_t timer_hz)
{
    if (timer_hz == 0 || timer_hz % 1'000'000 != 0 || timer_hz / 1'000'000 > 65536) {
        return false;
    }

    CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;
    DWT->CYCCNT = 0;
    DWT->CTRL |= DWT_CTRL_CYCCNTENA_Msk;

    LL_APB1_GRP1_EnableClock(LL_APB1_GRP1_PERIPH_TIM6);
    (void)RCC->APB1LENR;
    TIM6->CR1 = TIM_CR1_URS;
    TIM6->PSC = timer_hz / 1'000'000 - 1;
    TIM6->ARR = UINT16_MAX;
    TIM6->EGR = TIM_EGR_UG;
    TIM6->SR = 0;
    TIM6->DIER = TIM_DIER_UIE;
    NVIC_ClearPendingIRQ(TIM6_DAC_IRQn);
    NVIC_SetPriority(TIM6_DAC_IRQn, 4); // No FreeRTOS calls.
    NVIC_EnableIRQ(TIM6_DAC_IRQn);
    TIM6->CR1 = TIM_CR1_URS | TIM_CR1_CEN;
    return true;
}

extern "C" void TIM6_DAC_IRQHandler()
{
    const uint32_t mask = __get_PRIMASK();
    __disable_irq();
    if ((TIM6->SR & TIM_SR_UIF) != 0) {
        TIM6->SR = 0;
        wraps = wraps + 1;
    }
    __set_PRIMASK(mask);
}

int64_t core_os::nowUs()
{
    // Snapshot the overflow count and counter without racing the timer IRQ.
    // If hardware overflowed before the flag read, read the low word again.
    const uint32_t mask = __get_PRIMASK();
    __disable_irq();
    const auto high = wraps;
    auto count = static_cast<uint16_t>(TIM6->CNT);
    const bool pending = (TIM6->SR & TIM_SR_UIF) != 0;
    if (pending) {
        count = static_cast<uint16_t>(TIM6->CNT);
    }
    __set_PRIMASK(mask);
    return stm32_boot::extendedTimerUs(high, count, pending);
}
