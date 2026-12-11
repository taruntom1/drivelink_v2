#include "clocks.hpp"

#include "stm32h7xx.h"
#include "stm32h7xx_ll_bus.h"
#include "stm32h7xx_ll_pwr.h"
#include "stm32h7xx_ll_rcc.h"
#include "stm32h7xx_ll_system.h"

#include "target_config.hpp"

static_assert(HSE_VALUE == target_stm32h723::kClockPlan.hse_hz,
              "HSE_VALUE must match selected board config");

namespace target_stm32h723 {
namespace {

constexpr uint32_t kWaitLimit = 10'000'000u;

template <typename Predicate>
bool waitUntil(Predicate&& predicate) noexcept {
    for (uint32_t i = 0; i < kWaitLimit; ++i) {
        if (predicate()) {
            return true;
        }
    }
    return false;
}

uint32_t mapPllInputRange(stm32_boot::PllInputRange range) noexcept {
    switch (range) {
        case stm32_boot::PllInputRange::Range1To2MHz:
            return LL_RCC_PLLINPUTRANGE_1_2;
        case stm32_boot::PllInputRange::Range2To4MHz:
            return LL_RCC_PLLINPUTRANGE_2_4;
        case stm32_boot::PllInputRange::Range4To8MHz:
            return LL_RCC_PLLINPUTRANGE_4_8;
        case stm32_boot::PllInputRange::Range8To16MHz:
        default:
            return LL_RCC_PLLINPUTRANGE_8_16;
    }
}

uint32_t mapPllVcoRange(stm32_boot::PllVcoRange range) noexcept {
    return (range == stm32_boot::PllVcoRange::Medium150To420MHz) ? LL_RCC_PLLVCORANGE_MEDIUM
                                                                 : LL_RCC_PLLVCORANGE_WIDE;
}

uint32_t mapSysClkDiv(uint16_t div) noexcept {
    switch (div) {
        case 1u:
            return LL_RCC_SYSCLK_DIV_1;
        case 2u:
            return LL_RCC_SYSCLK_DIV_2;
        case 4u:
            return LL_RCC_SYSCLK_DIV_4;
        case 8u:
            return LL_RCC_SYSCLK_DIV_8;
        case 16u:
            return LL_RCC_SYSCLK_DIV_16;
        case 64u:
            return LL_RCC_SYSCLK_DIV_64;
        case 128u:
            return LL_RCC_SYSCLK_DIV_128;
        case 256u:
            return LL_RCC_SYSCLK_DIV_256;
        case 512u:
        default:
            return LL_RCC_SYSCLK_DIV_512;
    }
}

uint32_t mapAhbDiv(uint16_t div) noexcept {
    switch (div) {
        case 1u:
            return LL_RCC_AHB_DIV_1;
        case 2u:
            return LL_RCC_AHB_DIV_2;
        case 4u:
            return LL_RCC_AHB_DIV_4;
        case 8u:
            return LL_RCC_AHB_DIV_8;
        case 16u:
            return LL_RCC_AHB_DIV_16;
        case 64u:
            return LL_RCC_AHB_DIV_64;
        case 128u:
            return LL_RCC_AHB_DIV_128;
        case 256u:
            return LL_RCC_AHB_DIV_256;
        case 512u:
        default:
            return LL_RCC_AHB_DIV_512;
    }
}

uint32_t mapApb1Div(uint8_t div) noexcept {
    switch (div) {
        case 1u:
            return LL_RCC_APB1_DIV_1;
        case 2u:
            return LL_RCC_APB1_DIV_2;
        case 4u:
            return LL_RCC_APB1_DIV_4;
        case 8u:
            return LL_RCC_APB1_DIV_8;
        case 16u:
        default:
            return LL_RCC_APB1_DIV_16;
    }
}

uint32_t mapApb2Div(uint8_t div) noexcept {
    switch (div) {
        case 1u:
            return LL_RCC_APB2_DIV_1;
        case 2u:
            return LL_RCC_APB2_DIV_2;
        case 4u:
            return LL_RCC_APB2_DIV_4;
        case 8u:
            return LL_RCC_APB2_DIV_8;
        case 16u:
        default:
            return LL_RCC_APB2_DIV_16;
    }
}

uint32_t mapApb3Div(uint8_t div) noexcept {
    switch (div) {
        case 1u:
            return LL_RCC_APB3_DIV_1;
        case 2u:
            return LL_RCC_APB3_DIV_2;
        case 4u:
            return LL_RCC_APB3_DIV_4;
        case 8u:
            return LL_RCC_APB3_DIV_8;
        case 16u:
        default:
            return LL_RCC_APB3_DIV_16;
    }
}

uint32_t mapApb4Div(uint8_t div) noexcept {
    switch (div) {
        case 1u:
            return LL_RCC_APB4_DIV_1;
        case 2u:
            return LL_RCC_APB4_DIV_2;
        case 4u:
            return LL_RCC_APB4_DIV_4;
        case 8u:
            return LL_RCC_APB4_DIV_8;
        case 16u:
        default:
            return LL_RCC_APB4_DIV_16;
    }
}

uint32_t mapFlashLatency(uint8_t ws) noexcept {
    switch (ws) {
        case 0u:
            return LL_FLASH_LATENCY_0;
        case 1u:
            return LL_FLASH_LATENCY_1;
        case 2u:
            return LL_FLASH_LATENCY_2;
        case 3u:
            return LL_FLASH_LATENCY_3;
        case 4u:
            return LL_FLASH_LATENCY_4;
        case 5u:
            return LL_FLASH_LATENCY_5;
        case 6u:
            return LL_FLASH_LATENCY_6;
        case 7u:
        default:
            return LL_FLASH_LATENCY_7;
    }
}

uint32_t mapFlashDelay(uint8_t wrhighfreq) noexcept {
    switch (wrhighfreq) {
        case 0u:
            return LL_FLASH_PROGRAMMING_DELAY_0;
        case 1u:
            return LL_FLASH_PROGRAMMING_DELAY_1;
        case 2u:
            return LL_FLASH_PROGRAMMING_DELAY_2;
        case 3u:
        default:
            return LL_FLASH_PROGRAMMING_DELAY_3;
    }
}

uint32_t mapVoltageScale(stm32_boot::VoltageScale vos) noexcept {
    switch (vos) {
        case stm32_boot::VoltageScale::Vos3:
            return LL_PWR_REGU_VOLTAGE_SCALE3;
        case stm32_boot::VoltageScale::Vos2:
            return LL_PWR_REGU_VOLTAGE_SCALE2;
        case stm32_boot::VoltageScale::Vos1:
            return LL_PWR_REGU_VOLTAGE_SCALE1;
        case stm32_boot::VoltageScale::Vos0:
        default:
            return LL_PWR_REGU_VOLTAGE_SCALE0;
    }
}

uint32_t mapUsbClockSource(stm32_boot::UsbClockSource src) noexcept {
    switch (src) {
        case stm32_boot::UsbClockSource::Pll1Q:
            return LL_RCC_USB_CLKSOURCE_PLL1Q;
        case stm32_boot::UsbClockSource::Pll3Q:
            return LL_RCC_USB_CLKSOURCE_PLL3Q;
        case stm32_boot::UsbClockSource::Hsi48:
            return LL_RCC_USB_CLKSOURCE_HSI48;
        case stm32_boot::UsbClockSource::Disabled:
        default:
            return LL_RCC_USB_CLKSOURCE_DISABLE;
    }
}

}  // namespace

bool initClocks() noexcept {
    static_assert(kClockSummary.valid, "Clock plan must validate at compile time");

    // 1. Move system clock to HSI and wait before touching PLLs/dividers (ROM DFU safety).
    LL_RCC_HSI_Enable();
    if (!waitUntil([]() { return LL_RCC_HSI_IsReady() != 0u; })) {
        return false;
    }

    LL_RCC_SetSysClkSource(LL_RCC_SYS_CLKSOURCE_HSI);
    if (!waitUntil([]() { return LL_RCC_GetSysClkSource() == LL_RCC_SYS_CLKSOURCE_STATUS_HSI; })) {
        return false;
    }

    // Reset bus dividers to safe /1 while at 64 MHz HSI.
    LL_RCC_SetSysPrescaler(LL_RCC_SYSCLK_DIV_1);
    LL_RCC_SetAHBPrescaler(LL_RCC_AHB_DIV_1);
    LL_RCC_SetAPB1Prescaler(LL_RCC_APB1_DIV_1);
    LL_RCC_SetAPB2Prescaler(LL_RCC_APB2_DIV_1);
    LL_RCC_SetAPB3Prescaler(LL_RCC_APB3_DIV_1);
    LL_RCC_SetAPB4Prescaler(LL_RCC_APB4_DIV_1);

    // Ensure USB peripheral clock is off (in case ROM DFU enabled it) before changing PLL/USBSEL.
    LL_AHB1_GRP1_DisableClock(LL_AHB1_GRP1_PERIPH_USB1OTGHS);
#if defined(USB2_OTG_HS)
    LL_AHB1_GRP1_DisableClock(LL_AHB1_GRP1_PERIPH_USB2OTGHS);
#endif
    LL_RCC_SetUSBClockSource(LL_RCC_USB_CLKSOURCE_DISABLE);

    // Disable all PLLs and wait for unlock before reconfiguring.
    LL_RCC_PLL1_Disable();
    LL_RCC_PLL2_Disable();
    LL_RCC_PLL3_Disable();
    LL_RCC_HSI48_Disable();
    if (!waitUntil([]() {
            return (LL_RCC_PLL1_IsReady() == 0u) && (LL_RCC_PLL2_IsReady() == 0u) &&
                   (LL_RCC_PLL3_IsReady() == 0u);
        })) {
        return false;
    }
    LL_RCC_HSE_Disable();

    // 2. PWR supply setting (write-once per POR; accept matching ROM value).
    if (LL_PWR_GetSupply() != LL_PWR_LDO_SUPPLY) {
        LL_PWR_ConfigSupply(LL_PWR_LDO_SUPPLY);
    }
    if (!waitUntil([]() { return LL_PWR_IsActiveFlag_ACTVOS() != 0u; })) {
        return false;
    }
    if ((PWR->CR3 & PWR_CR3_LDOEN) != PWR_CR3_LDOEN || (PWR->CR3 & PWR_CR3_BYPASS) != 0u) {
        return false;
    }

    // 3. Voltage scaling before raising frequencies.
    LL_PWR_SetRegulVoltageScaling(mapVoltageScale(kClockPlan.vos));
    if (!waitUntil([]() { return LL_PWR_IsActiveFlag_VOS() != 0u; })) {
        return false;
    }

    // 4. Flash latency and WRHIGHFREQ derived from the validated AXI clock and VOS.
    const uint32_t target_ws = mapFlashLatency(kClockSummary.flash.wait_states);
    const uint32_t target_delay = mapFlashDelay(kClockSummary.flash.wrhighfreq);
    LL_FLASH_SetLatency(target_ws);
    LL_FLASH_SetProgrammingDelay(target_delay);
    if (!waitUntil([target_ws, target_delay]() {
            return (LL_FLASH_GetLatency() == target_ws) &&
                   (LL_FLASH_GetProgrammingDelay() == target_delay);
        })) {
        return false;
    }

    // 5. Start external HSE crystal.
    LL_RCC_HSE_DisableBypass();
    LL_RCC_HSE_Enable();
    if (!waitUntil([]() { return LL_RCC_HSE_IsReady() != 0u; })) {
        return false;
    }

    // 6. Configure and lock PLL1 from kClockPlan.
    LL_RCC_PLL_SetSource(LL_RCC_PLLSOURCE_HSE);
    LL_RCC_PLL1_SetVCOInputRange(mapPllInputRange(kClockPlan.pll1.input_range));
    LL_RCC_PLL1_SetVCOOutputRange(mapPllVcoRange(kClockPlan.pll1.vco_range));
    LL_RCC_PLL1_SetM(kClockPlan.pll1.m);
    LL_RCC_PLL1_SetN(kClockPlan.pll1.n);
    LL_RCC_PLL1_SetP(kClockPlan.pll1.p);
    LL_RCC_PLL1_SetQ(kClockPlan.pll1.q);
    LL_RCC_PLL1_SetR(kClockPlan.pll1.r);
    LL_RCC_PLL1FRACN_Disable();
    if (kClockPlan.pll1.p_en) {
        LL_RCC_PLL1P_Enable();
    } else {
        LL_RCC_PLL1P_Disable();
    }
    if (kClockPlan.pll1.q_en) {
        LL_RCC_PLL1Q_Enable();
    } else {
        LL_RCC_PLL1Q_Disable();
    }
    if (kClockPlan.pll1.r_en) {
        LL_RCC_PLL1R_Enable();
    } else {
        LL_RCC_PLL1R_Disable();
    }

    LL_RCC_PLL1_Enable();
    if (!waitUntil([]() { return LL_RCC_PLL1_IsReady() != 0u; })) {
        return false;
    }

    // 7. Program all domain dividers BEFORE switching SYSCLK to PLL1.
    LL_RCC_SetSysPrescaler(mapSysClkDiv(kClockPlan.dividers.d1cpre));
    LL_RCC_SetAHBPrescaler(mapAhbDiv(kClockPlan.dividers.hpre));
    LL_RCC_SetAPB1Prescaler(mapApb1Div(kClockPlan.dividers.d2ppre1));
    LL_RCC_SetAPB2Prescaler(mapApb2Div(kClockPlan.dividers.d2ppre2));
    LL_RCC_SetAPB3Prescaler(mapApb3Div(kClockPlan.dividers.d1ppre));
    LL_RCC_SetAPB4Prescaler(mapApb4Div(kClockPlan.dividers.d3ppre));
    __DSB();

    // 8. Switch SYSCLK to PLL1.
    LL_RCC_SetSysClkSource(LL_RCC_SYS_CLKSOURCE_PLL1);
    if (!waitUntil([]() { return LL_RCC_GetSysClkSource() == LL_RCC_SYS_CLKSOURCE_STATUS_PLL1; })) {
        return false;
    }

    // 9. Select USB kernel clock source (48 MHz from PLL1Q).
    LL_RCC_SetUSBClockSource(mapUsbClockSource(kClockPlan.usb_source));

    SystemCoreClockUpdate();
    const ClockRates actual = queryClockRates();
    return (SystemCoreClock == kClockSummary.cpu_hz) &&
           (actual.cpu_hz == kClockSummary.cpu_hz) &&
           (actual.hclk_hz == kClockSummary.axi_hz) &&
           (actual.pclk1_hz == kClockSummary.apb1_hz) &&
           (actual.pclk2_hz == kClockSummary.apb2_hz) &&
           (actual.pclk3_hz == kClockSummary.apb3_hz) &&
           (actual.pclk4_hz == kClockSummary.apb4_hz) &&
           (actual.usb_hz == kClockSummary.usb_hz);
}

ClockRates queryClockRates() noexcept {
    LL_RCC_ClocksTypeDef clocks{};
    LL_RCC_GetSystemClocksFreq(&clocks);

    const uint32_t d1cpre_shift =
        D1CorePrescTable[(RCC->D1CFGR & RCC_D1CFGR_D1CPRE) >> RCC_D1CFGR_D1CPRE_Pos] & 0x1Fu;

    ClockRates rates{};
    rates.sysclk_hz = clocks.SYSCLK_Frequency;
    rates.cpu_hz = clocks.SYSCLK_Frequency >> d1cpre_shift;
    rates.hclk_hz = clocks.HCLK_Frequency;
    rates.pclk1_hz = clocks.PCLK1_Frequency;
    rates.pclk2_hz = clocks.PCLK2_Frequency;
    rates.pclk3_hz = clocks.PCLK3_Frequency;
    rates.pclk4_hz = clocks.PCLK4_Frequency;
    rates.usb_hz = LL_RCC_GetUSBClockFreq(LL_RCC_USB_CLKSOURCE);
    return rates;
}

}  // namespace target_stm32h723
