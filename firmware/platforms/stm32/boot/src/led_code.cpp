#include "stm32_boot/led_code.hpp"

namespace stm32_boot {
namespace {

inline constexpr uint32_t kBlinkOnMs = 150u;
inline constexpr uint32_t kBlinkOffMs = 150u;
inline constexpr uint32_t kBlinkPeriodMs = kBlinkOnMs + kBlinkOffMs;
inline constexpr uint32_t kPauseMs = 1100u;

}  // namespace

uint8_t blinkCountForCode(LedCode code) {
    switch (code) {
        case LedCode::HealthyHeartbeat:
            return 1u;
        case LedCode::LoaderNoValidApp:
            return 2u;
        case LedCode::ClockInitFail:
            return 3u;
        case LedCode::CrashHardFault:
            return 4u;
        case LedCode::CrashMemManage:
            return 5u;
        case LedCode::CrashBusFault:
            return 6u;
        case LedCode::CrashUsageFault:
            return 7u;
        case LedCode::CrashWatchdog:
            return 8u;
        case LedCode::CrashOther:
            return 9u;
        case LedCode::DfuArming:
            return 0u;
    }
    return 9u;
}

LedCode ledCodeForCrash(CrashReason reason) {
    switch (reason) {
        case CrashReason::None:
            return LedCode::HealthyHeartbeat;
        case CrashReason::HardFault:
            return LedCode::CrashHardFault;
        case CrashReason::MemManage:
            return LedCode::CrashMemManage;
        case CrashReason::BusFault:
            return LedCode::CrashBusFault;
        case CrashReason::UsageFault:
            return LedCode::CrashUsageFault;
        case CrashReason::Watchdog:
            return LedCode::CrashWatchdog;
        case CrashReason::ClockInitFail:
            return LedCode::ClockInitFail;
        case CrashReason::Assert:
        case CrashReason::UnexpectedException:
            return LedCode::CrashOther;
    }
    return LedCode::CrashOther;
}

bool ledStateAt(LedCode code, uint32_t elapsed_ms) {
    if (code == LedCode::HealthyHeartbeat) {
        return (elapsed_ms % 1000u) < 120u;
    }
    if (code == LedCode::DfuArming) {
        return (elapsed_ms % 100u) < 50u;
    }
    const uint32_t count = blinkCountForCode(code);
    const uint32_t burst_ms = count * kBlinkPeriodMs;
    const uint32_t cycle_ms = burst_ms + kPauseMs;
    const uint32_t phase = elapsed_ms % cycle_ms;
    if (phase >= burst_ms) {
        return false;
    }
    return (phase % kBlinkPeriodMs) < kBlinkOnMs;
}

}  // namespace stm32_boot
