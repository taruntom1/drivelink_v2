#pragma once

#include <cstdint>

#include "stm32_boot/handoff.hpp"

namespace stm32_boot {

enum class LedCode : uint8_t {
    HealthyHeartbeat = 0,
    LoaderNoValidApp = 1,
    ClockInitFail = 2,
    CrashHardFault = 3,
    CrashMemManage = 4,
    CrashBusFault = 5,
    CrashUsageFault = 6,
    CrashWatchdog = 7,
    CrashOther = 8,
    DfuArming = 9,
};

uint8_t blinkCountForCode(LedCode code);
LedCode ledCodeForCrash(CrashReason reason);
bool ledStateAt(LedCode code, uint32_t elapsed_ms);

}  // namespace stm32_boot
