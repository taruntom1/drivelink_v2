#include <cstdint>

#include "FreeRTOS.h"
#include "task.h"

#include "stm32h7xx.h"
#include "stm32h7xx_ll_bus.h"
#include "stm32h7xx_ll_iwdg.h"

#include "board_io.hpp"
#include "clocks.hpp"
#include "drivelink/hwcaps/registry.hpp"
#include "mpu_config.hpp"
#include "stm32_boot/handoff.hpp"
#include "stm32_boot/led_code.hpp"
#include "stm32_cm7/fault_handlers.hpp"
#include "stm32_cm7/sram_retention.hpp"
#include "target/memory_map.hpp"
#include "target_config.hpp"

extern "C" {

// FreeRTOS heap placed explicitly in AXI SRAM rather than DTCM .bss (D-85 / M7 DMA readiness).
alignas(8) uint8_t ucHeap[configTOTAL_HEAP_SIZE] DRIVELINK_AXISRAM_BSS;

void vApplicationStackOverflowHook(TaskHandle_t /*xTask*/, char* /*pcTaskName*/) {
    __asm volatile("udf #0");
    for (;;) {
    }
}

void vApplicationMallocFailedHook(void) {
    __asm volatile("udf #0");
    for (;;) {
    }
}

}  // extern "C"

namespace {

constexpr uint32_t kTickPeriodMs = 1000u / configTICK_RATE_HZ;  // 10 ms at 100 Hz.
constexpr uint32_t kShortPressMinMs = 50u;
constexpr uint32_t kShortPressMaxMs = 1500u;
constexpr uint32_t kDfuHoldMs = 2000u;
constexpr uint32_t kIwdgReloadCount = 4000u;  // ~4 s at 32 kHz LSI / 32.

stm32_boot::LedCode g_boot_led_code = stm32_boot::LedCode::HealthyHeartbeat;
volatile uint32_t g_clock_fail_ticks_ms = 0u;

[[noreturn]] void requestDfuAndReset() noexcept {
    stm32_boot::HandoffBlock raw{};
    stm32_boot::copyHandoffFromVolatile(*target_stm32h723::mem::handoffBlock(), raw);
    stm32_boot::HandoffBlock block{};
    if (!stm32_boot::decodeHandoff(raw, block)) {
        stm32_boot::initEmptyHandoff(block, 0u);
    }
    stm32_boot::setDfuRequest(block);
    stm32_cm7::writeHandoffBlock(*target_stm32h723::mem::handoffBlock(),
                                 block,
                                 target_stm32h723::mem::eccFlushWord());
    NVIC_SystemReset();
    for (;;) {
    }
}

stm32_boot::LedCode latchAndConsumeBootCode() noexcept {
    stm32_boot::HandoffBlock raw{};
    stm32_boot::copyHandoffFromVolatile(*target_stm32h723::mem::handoffBlock(), raw);
    stm32_boot::HandoffBlock block{};
    if (!stm32_boot::decodeHandoff(raw, block)) {
        stm32_boot::initEmptyHandoff(block, 0u);
        stm32_cm7::writeHandoffBlock(*target_stm32h723::mem::handoffBlock(),
                                     block,
                                     target_stm32h723::mem::eccFlushWord());
        return stm32_boot::LedCode::HealthyHeartbeat;
    }

    stm32_boot::LedCode code = stm32_boot::LedCode::HealthyHeartbeat;
    stm32_boot::CrashInfo crash{};
    if (stm32_boot::readCrash(block, crash)) {
        code = stm32_boot::ledCodeForCrash(crash.reason);
        // Crash code is shown for this boot only; consume immediately so NRST clears it.
        stm32_boot::clearCrash(block);
        stm32_cm7::writeHandoffBlock(*target_stm32h723::mem::handoffBlock(),
                                     block,
                                     target_stm32h723::mem::eccFlushWord());
    } else if ((block.reset_flags & RCC_RSR_IWDG1RSTF) != 0u) {
        code = stm32_boot::LedCode::CrashWatchdog;
    }
    return code;
}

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

bool isPeripheralResetClean() noexcept {
    if ((RCC->AHB1ENR & RCC_AHB1ENR_USB1OTGHSEN) != 0u) {
        return false;
    }
    if ((RCC->AHB4ENR & RCC_AHB4ENR_GPIOAEN) != 0u) {
        return false;
    }
    LL_AHB4_GRP1_EnableClock(LL_AHB4_GRP1_PERIPH_GPIOA);
    (void)RCC->AHB4ENR;
    const uint32_t moder_a = GPIOA->MODER;
    LL_AHB4_GRP1_DisableClock(LL_AHB4_GRP1_PERIPH_GPIOA);
    (void)RCC->AHB4ENR;
    // PA11 (bits 23:22) and PA12 (bits 25:24) must be Analog (0b11) at reset, not ROM DFU AF.
    constexpr uint32_t kUsbPinsMask = (0x3u << (11u * 2u)) | (0x3u << (12u * 2u));
    return (moder_a & kUsbPinsMask) == kUsbPinsMask;
}

[[noreturn]] void clockFailureLoop() noexcept {
    SystemCoreClockUpdate();
    const uint32_t reload = (SystemCoreClock >= 1000u) ? (SystemCoreClock / 1000u) : 64'000u;
    SysTick->CTRL = 0u;
    SysTick->LOAD = reload - 1u;
    SysTick->VAL = 0u;
    SysTick->CTRL = SysTick_CTRL_CLKSOURCE_Msk | SysTick_CTRL_ENABLE_Msk;

    bool prev_pressed = false;
    uint32_t press_start_ms = 0u;

    for (;;) {
        const uint32_t now_ms = g_clock_fail_ticks_ms;
        // SysTick_Handler belongs to FreeRTOS in normal runs, so poll SysTick COUNTFLAG here.
        if ((SysTick->CTRL & SysTick_CTRL_COUNTFLAG_Msk) != 0u) {
            g_clock_fail_ticks_ms = g_clock_fail_ticks_ms + 1u;
        }
        const bool pressed = target_stm32h723::keyPressed();
        stm32_boot::LedCode active_code = stm32_boot::LedCode::ClockInitFail;
        if (pressed) {
            if (!prev_pressed) {
                press_start_ms = now_ms;
            }
            const uint32_t held_ms = now_ms - press_start_ms;
            if (held_ms >= kDfuHoldMs) {
                requestDfuAndReset();
            }
            if (held_ms >= kShortPressMaxMs) {
                active_code = stm32_boot::LedCode::DfuArming;
            }
        }
        prev_pressed = pressed;
        target_stm32h723::ledSet(stm32_boot::ledStateAt(active_code, now_ms));
    }
}

void appTask(void* /*arg*/) {
    TickType_t last_wake = xTaskGetTickCount();
    uint32_t elapsed_ms = 0u;
    bool prev_pressed = false;
    uint32_t press_start_ms = 0u;

    for (;;) {
        LL_IWDG_ReloadCounter(IWDG1);

        const bool pressed = target_stm32h723::keyPressed();
        stm32_boot::LedCode display_code = g_boot_led_code;

        if (pressed) {
            if (!prev_pressed) {
                press_start_ms = elapsed_ms;
            }
            const uint32_t held_ms = elapsed_ms - press_start_ms;
            if (held_ms >= kDfuHoldMs) {
                requestDfuAndReset();
            }
            if (held_ms >= kShortPressMaxMs) {
                display_code = stm32_boot::LedCode::DfuArming;
            }
        } else if (prev_pressed) {
            const uint32_t held_ms = elapsed_ms - press_start_ms;
            if ((held_ms >= kShortPressMinMs) && (held_ms < kShortPressMaxMs)) {
                // Deliberate UsageFault for K1 short-press bench verification (7-blink code).
                __asm volatile("udf #0");
            }
        }
        prev_pressed = pressed;

        target_stm32h723::ledSet(stm32_boot::ledStateAt(display_code, elapsed_ms));
        elapsed_ms += kTickPeriodMs;
        vTaskDelayUntil(&last_wake, pdMS_TO_TICKS(kTickPeriodMs));
    }
}

}  // namespace

int main() {
    target_stm32h723::initMpuAndCaches();
    stm32_cm7::configureFaultHandlers(target_stm32h723::mem::handoffBlock(),
                                      target_stm32h723::mem::eccFlushWord());
    if (!isPeripheralResetClean()) {
        drivelinkStm32FaultHandler(
            nullptr, static_cast<uint32_t>(stm32_boot::CrashReason::Assert), 0u);
    }
    target_stm32h723::boardIoInit();

    if (drivelink::hwcaps::findBoard(target_stm32h723::kSelectedBoard.board_id) == nullptr) {
        __asm volatile("udf #0");
    }

    if (!target_stm32h723::initClocks()) {
        clockFailureLoop();
    }

    g_boot_led_code = latchAndConsumeBootCode();

    if (!startSoftwareIwdg()) {
        __asm volatile("udf #0");
    }

    const BaseType_t created =
        xTaskCreate(&appTask, "h723_main", 512u, nullptr, tskIDLE_PRIORITY + 1u, nullptr);
    if (created != pdPASS) {
        __asm volatile("udf #0");
    }

    vTaskStartScheduler();
    for (;;) {
    }
}
