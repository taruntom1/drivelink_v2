#include <cstdint>

#include "stm32h7xx.h"
#include "stm32h7xx_ll_iwdg.h"

#include "board_io.hpp"
#include "stm32_boot/app_vector.hpp"
#include "stm32_boot/handoff.hpp"
#include "stm32_boot/led_code.hpp"
#include "stm32_cm7/fault_handlers.hpp"
#include "stm32_cm7/rom_jump.hpp"
#include "stm32_cm7/sram_retention.hpp"
#include "target/memory_map.hpp"
#include "target_config.hpp"

namespace {

constexpr uint32_t kIwdgReloadCount = 4000; // Approximately four seconds.

bool startSoftwareIwdg() noexcept {
    LL_IWDG_Enable(IWDG1);
    LL_IWDG_EnableWriteAccess(IWDG1);
    LL_IWDG_SetPrescaler(IWDG1, LL_IWDG_PRESCALER_32);
    LL_IWDG_SetReloadCounter(IWDG1, kIwdgReloadCount);
    for (uint32_t i = 0u; i < 1'000'000u; ++i) {
        if (LL_IWDG_IsReady(IWDG1) != 0u) {
            LL_IWDG_ReloadCounter(IWDG1);
            return true;
        }
    }
    return false;
}

} // namespace

extern "C" void loaderEarlyCheck(void) {
    // Minimal register-only entry: must not rely on .data, .bss, or PWR_CR3 writes.
    const uint32_t rsr = RCC->RSR;
    const bool is_por_or_bor = (rsr & (RCC_RSR_PORRSTF | RCC_RSR_BORRSTF)) != 0u;
    const bool entered_without_reset =
        (SCB->VTOR != target_stm32h723::mem::kLoaderFlashOrigin) ||
        ((RCC->AHB1ENR & RCC_AHB1ENR_USB1OTGHSEN) != 0u) ||
        ((RCC->CR & (RCC_CR_PLL1ON | RCC_CR_HSI48ON)) != 0u);

    stm32_boot::HandoffBlock block{};
    bool enter_dfu = false;

    if (is_por_or_bor) {
        // SRAM4 holds uninitialized ECC after POR/BOR; never read before writing 32-bit words.
        stm32_boot::initEmptyHandoff(block, rsr);
    } else {
        stm32_boot::HandoffBlock raw{};
        stm32_boot::copyHandoffFromVolatile(*target_stm32h723::mem::handoffBlock(), raw);
        const bool valid = stm32_boot::decodeHandoff(raw, block);
        if (!valid) {
            stm32_boot::initEmptyHandoff(block, rsr);
        } else {
            stm32_boot::setResetFlags(block, rsr);
            enter_dfu = !entered_without_reset && stm32_boot::isDfuRequested(block);
            if (stm32_boot::isDfuRequested(block)) {
                stm32_boot::clearDfuRequest(block);
                stm32_boot::markStartupHealthy(block);
            }
        }
    }

    // Write the handoff block first, then clear RCC->RSR so a reset mid-POR cannot
    // clear PORRSTF before SRAM4 ECC is initialized.
    stm32_cm7::writeHandoffBlock(*target_stm32h723::mem::handoffBlock(),
                                 block,
                                 target_stm32h723::mem::eccFlushWord());
    RCC->RSR |= RCC_RSR_RMVF;
    __DSB();

    if (entered_without_reset) {
        // Entered without a hardware reset (e.g. ROM DFU Go -s 0x08000000): reset MCU so
        // GPIOs (PA11/PA12), USB OTG core, clocks, VTOR, and NVIC return to reset defaults.
        NVIC_SystemReset();
        for (;;) {
        }
    }

    if (enter_dfu) {
        stm32_cm7::jumpToVectorTable(target_stm32h723::kRomDfuBase);
    }
}

int main() {
    stm32_cm7::configureFaultHandlers(
        target_stm32h723::mem::handoffBlock(), target_stm32h723::mem::eccFlushWord());
    __enable_irq();

    const auto* app_vec =
        reinterpret_cast<const volatile uint32_t*>(target_stm32h723::mem::kAppFlashOrigin);
    const uint32_t app_sp = app_vec[0];
    const uint32_t app_pc = app_vec[1];

    stm32_boot::HandoffBlock raw{};
    stm32_boot::HandoffBlock block{};
    stm32_boot::copyHandoffFromVolatile(*target_stm32h723::mem::handoffBlock(), raw);
    if (!stm32_boot::decodeHandoff(raw, block)) {
        stm32_boot::initEmptyHandoff(block, 0);
    }
    const bool crash_reset = (block.reset_flags & (RCC_RSR_IWDG1RSTF | RCC_RSR_SFTRSTF)) != 0;
    const bool hold = stm32_boot::countStartupFailure(block, crash_reset);
    if ((block.reset_flags & RCC_RSR_IWDG1RSTF) != 0) {
        stm32_boot::recordCrash(block, {.reason = stm32_boot::CrashReason::Watchdog});
    }
    stm32_cm7::writeHandoffBlock(*target_stm32h723::mem::handoffBlock(),
                                  block, target_stm32h723::mem::eccFlushWord());

    if (!hold && stm32_boot::isValidAppVectorTable(
            app_sp,
            app_pc,
            target_stm32h723::mem::kAppRamRanges,
            sizeof(target_stm32h723::mem::kAppRamRanges) /
                sizeof(target_stm32h723::mem::kAppRamRanges[0]),
            target_stm32h723::mem::kAppFlashOrigin,
            target_stm32h723::mem::kAppFlashEnd)) {
        stm32_boot::markStartupPending(block);
        stm32_cm7::writeHandoffBlock(*target_stm32h723::mem::handoffBlock(),
                                      block, target_stm32h723::mem::eccFlushWord());
        if (startSoftwareIwdg()) {
            stm32_cm7::jumpToVectorTable(target_stm32h723::mem::kAppFlashOrigin);
        }
        NVIC_SystemReset();
    }

    // No valid app in sector 1: quiesce ROM state, set VTOR, and poll SysTick at current SYSCLK.
    __disable_irq();
    SysTick->CTRL = 0u;
    for (uint32_t i = 0u; i < (sizeof(NVIC->ICER) / sizeof(NVIC->ICER[0])); ++i) {
        NVIC->ICER[i] = 0xFFFFFFFFu;
        NVIC->ICPR[i] = 0xFFFFFFFFu;
    }
    SCB->VTOR = target_stm32h723::mem::kLoaderFlashOrigin;
    __DSB();
    __ISB();

    target_stm32h723::boardIoInit();
    SystemCoreClockUpdate();
    uint32_t reload = (SystemCoreClock >= 1000u) ? (SystemCoreClock / 1000u) : 64'000u;
    if (reload > 0x01000000u) {
        reload = 0x01000000u;
    }
    SysTick->LOAD = reload - 1u;
    SysTick->VAL = 0u;
    SysTick->CTRL = SysTick_CTRL_CLKSOURCE_Msk | SysTick_CTRL_ENABLE_Msk;

    auto code = stm32_boot::LedCode::LoaderNoValidApp;
    if (hold) {
        stm32_boot::CrashInfo fault{};
        code = (block.reset_flags & RCC_RSR_IWDG1RSTF) != 0
            ? stm32_boot::LedCode::CrashWatchdog
            : stm32_boot::readCrash(block, fault)
                ? stm32_boot::ledCodeForCrash(fault.reason)
                : stm32_boot::LedCode::CrashOther;
    }
    uint32_t elapsed_ms = 0u;
    uint32_t pressed_ms = 0u;
    for (;;) {
        if ((SysTick->CTRL & SysTick_CTRL_COUNTFLAG_Msk) != 0u) {
            ++elapsed_ms;
            pressed_ms = target_stm32h723::keyPressed() ? pressed_ms + 1 : 0;
            if (pressed_ms >= 2000) {
                stm32_boot::markStartupHealthy(block);
                stm32_boot::setDfuRequest(block);
                stm32_cm7::writeHandoffBlock(*target_stm32h723::mem::handoffBlock(),
                                              block, target_stm32h723::mem::eccFlushWord());
                NVIC_SystemReset();
            }
        }
        target_stm32h723::ledSet(
            stm32_boot::ledStateAt(code, elapsed_ms));
    }
}
