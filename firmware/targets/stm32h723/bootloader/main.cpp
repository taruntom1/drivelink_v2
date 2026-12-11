#include <cstdint>

#include "stm32h7xx.h"

#include "board_io.hpp"
#include "stm32_boot/app_vector.hpp"
#include "stm32_boot/handoff.hpp"
#include "stm32_boot/led_code.hpp"
#include "stm32_cm7/rom_jump.hpp"
#include "stm32_cm7/sram_retention.hpp"
#include "target/memory_map.hpp"
#include "target_config.hpp"

namespace {

volatile uint32_t g_ms_ticks = 0u;

}  // namespace

extern "C" void SysTick_Handler(void) {
    g_ms_ticks = g_ms_ticks + 1u;
}

extern "C" void loaderEarlyCheck(void) {
    // Minimal register-only entry: must not rely on .data, .bss, or PWR_CR3 writes.
    const uint32_t rsr = RCC->RSR;
    const bool is_por_or_bor = (rsr & (RCC_RSR_PORRSTF | RCC_RSR_BORRSTF)) != 0u;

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
            enter_dfu = stm32_boot::isDfuRequested(block);
            if (enter_dfu) {
                stm32_boot::clearDfuRequest(block);
            }
        }
    }

    // Loader owns RCC->RSR: snapshot into handoff and clear so flags do not accumulate.
    RCC->RSR |= RCC_RSR_RMVF;
    stm32_cm7::writeHandoffBlock(*target_stm32h723::mem::handoffBlock(),
                                 block,
                                 target_stm32h723::mem::eccFlushWord());

    if (enter_dfu) {
        stm32_cm7::jumpToVectorTable(target_stm32h723::kRomDfuBase);
    }
}

int main() {
    const auto* app_vec =
        reinterpret_cast<const volatile uint32_t*>(target_stm32h723::mem::kAppFlashOrigin);
    const uint32_t app_sp = app_vec[0];
    const uint32_t app_pc = app_vec[1];

    if (stm32_boot::isValidAppVectorTable(
            app_sp,
            app_pc,
            target_stm32h723::mem::kAppRamRanges,
            sizeof(target_stm32h723::mem::kAppRamRanges) /
                sizeof(target_stm32h723::mem::kAppRamRanges[0]),
            target_stm32h723::mem::kAppFlashOrigin,
            target_stm32h723::mem::kAppFlashEnd)) {
        stm32_cm7::jumpToVectorTable(target_stm32h723::mem::kAppFlashOrigin);
    }

    // No valid app in sector 1: blink LoaderNoValidApp code at current SYSCLK.
    target_stm32h723::boardIoInit();
    SystemCoreClockUpdate();
    const uint32_t reload = (SystemCoreClock >= 1000u) ? (SystemCoreClock / 1000u) : 64'000u;
    SysTick_Config(reload);
    __enable_irq();

    for (;;) {
        const uint32_t elapsed = g_ms_ticks;
        target_stm32h723::ledSet(
            stm32_boot::ledStateAt(stm32_boot::LedCode::LoaderNoValidApp, elapsed));
        __WFI();
    }
}
