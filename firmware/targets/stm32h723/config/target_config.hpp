#pragma once

#include <cstdint>

#include "drivelink/hwcaps/registry.hpp"
#include "stm32_boot/clock_plan.hpp"

namespace target_stm32h723 {

struct BoardTargetConfig {
    drivelink::hwcaps::BoardId board_id;
    uint32_t hse_hz;
};

// Crystal frequency is board data (D-7), never hard-coded inside clocks.cpp.
constexpr BoardTargetConfig boardConfigFor(drivelink::hwcaps::BoardId id) {
    switch (id) {
        case drivelink::hwcaps::BoardId::WeactMiniStm32h723:
        default:
            return {drivelink::hwcaps::BoardId::WeactMiniStm32h723, 25'000'000u};
    }
}

inline constexpr auto kSelectedBoard = boardConfigFor(drivelink::hwcaps::BoardId::WeactMiniStm32h723);

// AN2606 STM32H72xxx/73xxx system-memory ROM bootloader entry address
// (open primary-source verification item in plans/multi_controller/phase-m6.md).
inline constexpr uint32_t kRomDfuBase = 0x1FF09800u;

// 480 MHz SYSCLK in VOS0 (no CPU_FREQ_BOOST): 480 MHz allows exact 48 MHz USB
// from PLL1Q (/10), whereas 520 MHz cannot integer-divide to 48 MHz.
inline constexpr stm32_boot::H723ClockPlan kClockPlan = {
    .hse_hz = kSelectedBoard.hse_hz,
    .supply = stm32_boot::SupplyConfig::Ldo,
    .vos = stm32_boot::VoltageScale::Vos0,
    .cpu_freq_boost = false,
    .pll1 = {
        .enabled = true,
        .m = 5u,
        .n = 96u,
        .p = 1u,
        .q = 10u,
        .r = 2u,
        .p_en = true,
        .q_en = true,
        .r_en = false,
        .input_range = stm32_boot::PllInputRange::Range4To8MHz,
        .vco_range = stm32_boot::PllVcoRange::Wide192To836MHz,
    },
    .pll2 = {},
    .pll3 = {},
    .dividers = {
        .d1cpre = 1u,
        .hpre = 2u,
        .d1ppre = 2u,
        .d2ppre1 = 2u,
        .d2ppre2 = 2u,
        .d3ppre = 2u,
    },
    .usb_source = stm32_boot::UsbClockSource::Pll1Q,
};

inline constexpr auto kClockSummary = stm32_boot::validateH723ClockPlan(kClockPlan);
static_assert(kClockSummary.valid, "Invalid STM32H723 clock plan");
static_assert(kClockSummary.cpu_hz == 480'000'000u);
static_assert(kClockSummary.axi_hz == 240'000'000u);
static_assert(kClockSummary.apb1_hz == 120'000'000u);
static_assert(kClockSummary.apb1_tim_hz == 240'000'000u);
static_assert(kClockSummary.usb_hz == 48'000'000u);
static_assert(kClockSummary.flash.wait_states == 3u);
static_assert(kClockSummary.flash.wrhighfreq == 3u);

}  // namespace target_stm32h723
