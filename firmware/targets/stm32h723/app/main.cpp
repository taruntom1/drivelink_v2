#include <atomic>
#include <cstdint>

#include "FreeRTOS.h"
#include "task.h"

#include "stm32h7xx.h"
#include "stm32h7xx_ll_bus.h"
#include "stm32h7xx_ll_iwdg.h"

#include "board_io.hpp"
#include "core_os/memory.hpp"
#include "drivelink/link.hpp"
#include "drivelink/protocol/framing.hpp"
#include "stm32_core_os/clock.hpp"
#include "stoppable_task.hpp"
#include "usb_cdc.hpp"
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

stm32_boot::LedCode bootLedCode() noexcept {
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
        // Retain the fault for diagnostics. A manual reset returns to the heartbeat.
        if ((block.reset_flags & (RCC_RSR_SFTRSTF | RCC_RSR_IWDG1RSTF)) == 0u) {
            return stm32_boot::LedCode::HealthyHeartbeat;
        }
    } else if ((block.reset_flags & RCC_RSR_IWDG1RSTF) != 0u) {
        code = stm32_boot::LedCode::CrashWatchdog;
    }
    return code;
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

void markHealthy() {
    stm32_boot::HandoffBlock raw{};
    stm32_boot::HandoffBlock block{};
    stm32_boot::copyHandoffFromVolatile(*target_stm32h723::mem::handoffBlock(), raw);
    if (stm32_boot::decodeHandoff(raw, block)) {
        stm32_boot::markStartupHealthy(block);
        stm32_cm7::writeHandoffBlock(*target_stm32h723::mem::handoffBlock(),
                                      block, target_stm32h723::mem::eccFlushWord());
    }
}

// M7c will expose these through the structured diagnostics service.
struct RuntimeStats {
    uint32_t main_stack;
    uint32_t idle_stack;
    uint32_t usb_stack;
    uint32_t rx_stack;
    uint32_t tx_stack;
    size_t free_heap;
};
volatile RuntimeStats runtime_stats{};
std::atomic<uint32_t> bad_time_requests{0};
std::atomic<uint32_t> dropped_time_replies{0};

rtos_util::StoppableTask* main_task = nullptr;

void appTask() {
    namespace link = drivelink::link;
    auto usb = target_stm32h723::startUsbCdc();
    constexpr link::Config config{
        drivelink::protocol::kMaxPayload, 8, 2,
        {"link_rx", 3072, tskIDLE_PRIORITY + 2},
        {"link_tx", 3072, tskIDLE_PRIORITY + 2},
    };
    // The setup task owns these for the lifetime of the firmware. Allocate
    // once so the RX/TX workspaces and registrations survive in AXI SRAM.
    link::Link cdc(std::move(usb), config);
    link::CallbackRegistration time;
    if (link::registerTimeResponder(cdc, time, [](link::TimeReplyError error) {
            auto& counter = error == link::TimeReplyError::BadRequest ? bad_time_requests : dropped_time_replies;
            counter.fetch_add(1, std::memory_order_relaxed);
        }) != link::Result::Ok) {
        __asm volatile("udf #0");
    }
    markHealthy();

    TickType_t last_wake = xTaskGetTickCount();
    uint32_t elapsed_ms = 0u;
    bool prev_pressed = false;
    uint32_t press_start_ms = 0u;

    while (!main_task->stopRequested()) {
        if (elapsed_ms % 1000 == 0) {
            const auto link_stack = cdc.stackHighWater();
            runtime_stats.main_stack = uxTaskGetStackHighWaterMark(nullptr) * sizeof(StackType_t);
            runtime_stats.idle_stack = uxTaskGetStackHighWaterMark(xTaskGetIdleTaskHandle()) * sizeof(StackType_t);
            runtime_stats.usb_stack = target_stm32h723::usbStackFreeBytes();
            runtime_stats.rx_stack = link_stack.rx_free;
            runtime_stats.tx_stack = link_stack.tx_free;
            runtime_stats.free_heap = core_os::freeInternalBytes();
        }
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

#if defined(DRIVELINK_H723_BENCH_FAULT)
    __asm volatile("udf #0");
#elif defined(DRIVELINK_H723_BENCH_HANG)
    for (;;) {
        __NOP();
    }
#endif
    if (!target_stm32h723::initClocks()) {
        clockFailureLoop();
    }

    g_boot_led_code = bootLedCode();
    if (!stm32_core_os::startClock(target_stm32h723::queryClockRates().pclk1_hz * 2)) {
        __asm volatile("udf #0");
    }

    rtos_util::StoppableTask task;
    main_task = &task;
    if (task.start("h723_main", 3072, tskIDLE_PRIORITY + 1, appTask) != 0) {
        __asm volatile("udf #0");
    }

    vTaskStartScheduler();
    for (;;) {
    }
}
