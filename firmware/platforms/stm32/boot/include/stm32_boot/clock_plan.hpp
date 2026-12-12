#pragma once

#include <cstdint>

namespace stm32_boot {

enum class SupplyConfig : uint8_t {
    Ldo = 0,
};

enum class VoltageScale : uint8_t {
    Vos3 = 3,
    Vos2 = 2,
    Vos1 = 1,
    Vos0 = 0,
};

enum class PllInputRange : uint8_t {
    Range1To2MHz = 0,
    Range2To4MHz = 1,
    Range4To8MHz = 2,
    Range8To16MHz = 3,
};

enum class PllVcoRange : uint8_t {
    Medium150To420MHz = 0,
    Wide192To836MHz = 1,
};

enum class UsbClockSource : uint8_t {
    Disabled = 0,
    Pll1Q = 1,
    Pll3Q = 2,
    Hsi48 = 3,
};

struct PllConfig {
    bool enabled = false;
    uint8_t m = 1u;
    uint16_t n = 4u;
    uint8_t p = 1u;
    uint8_t q = 2u;
    uint8_t r = 2u;
    bool p_en = false;
    bool q_en = false;
    bool r_en = false;
    PllInputRange input_range = PllInputRange::Range4To8MHz;
    PllVcoRange vco_range = PllVcoRange::Wide192To836MHz;
};

struct BusDividers {
    uint16_t d1cpre = 1u;
    uint16_t hpre = 1u;
    uint8_t d1ppre = 1u;
    uint8_t d2ppre1 = 1u;
    uint8_t d2ppre2 = 1u;
    uint8_t d3ppre = 1u;
};

struct FlashTiming {
    bool valid = false;
    uint8_t wait_states = 0u;
    uint8_t wrhighfreq = 0u;
};

struct H723ClockPlan {
    uint32_t hse_hz = 0u;
    SupplyConfig supply = SupplyConfig::Ldo;
    VoltageScale vos = VoltageScale::Vos0;
    bool cpu_freq_boost = false;
    PllConfig pll1{};
    PllConfig pll2{};
    PllConfig pll3{};
    BusDividers dividers{};
    UsbClockSource usb_source = UsbClockSource::Disabled;
};

enum class ClockError : uint8_t {
    Ok = 0,
    InvalidHse,
    InvalidPllConfig,
    InvalidPllInputRange,
    InvalidPllVcoRange,
    InvalidDivider,
    CpuFreqExceeded,
    AxiFreqExceeded,
    ApbFreqExceeded,
    InvalidUsbClock,
    InvalidFlashTiming,
};

struct ClockValidationResult {
    bool valid = false;
    ClockError error = ClockError::Ok;
    uint32_t sysclk_hz = 0u;
    uint32_t cpu_hz = 0u;
    uint32_t axi_hz = 0u;
    uint32_t apb1_hz = 0u;
    uint32_t apb2_hz = 0u;
    uint32_t apb3_hz = 0u;
    uint32_t apb4_hz = 0u;
    uint32_t apb1_tim_hz = 0u;
    uint32_t apb2_tim_hz = 0u;
    uint32_t usb_hz = 0u;
    FlashTiming flash{};
};

namespace detail {

constexpr bool isValidCoreOrAhbDivider(uint16_t div) {
    return div == 1u || div == 2u || div == 4u || div == 8u || div == 16u ||
           div == 64u || div == 128u || div == 256u || div == 512u;
}

constexpr bool isValidApbDivider(uint8_t div) {
    return div == 1u || div == 2u || div == 4u || div == 8u || div == 16u;
}

constexpr bool inputMatchesRange(uint32_t ref_hz, PllInputRange range) {
    switch (range) {
        case PllInputRange::Range1To2MHz:
            return ref_hz >= 1'000'000u && ref_hz <= 2'000'000u;
        case PllInputRange::Range2To4MHz:
            return ref_hz >= 2'000'000u && ref_hz <= 4'000'000u;
        case PllInputRange::Range4To8MHz:
            return ref_hz >= 4'000'000u && ref_hz <= 8'000'000u;
        case PllInputRange::Range8To16MHz:
            return ref_hz >= 8'000'000u && ref_hz <= 16'000'000u;
    }
    return false;
}

constexpr bool vcoMatchesRange(uint64_t vco_hz, PllVcoRange range) {
    switch (range) {
        case PllVcoRange::Medium150To420MHz:
            return vco_hz >= 150'000'000ull && vco_hz <= 420'000'000ull;
        case PllVcoRange::Wide192To836MHz:
            return vco_hz >= 192'000'000ull && vco_hz <= 836'000'000ull;
    }
    return false;
}

constexpr uint32_t maxCpuHz(VoltageScale vos, bool cpu_freq_boost) {
    switch (vos) {
        case VoltageScale::Vos0:
            return cpu_freq_boost ? 550'000'000u : 520'000'000u;
        case VoltageScale::Vos1:
            return 400'000'000u;
        case VoltageScale::Vos2:
            return 300'000'000u;
        case VoltageScale::Vos3:
            return 170'000'000u;
    }
    return 0u;
}

constexpr uint32_t maxAxiHz(VoltageScale vos, bool cpu_freq_boost) {
    switch (vos) {
        case VoltageScale::Vos0:
            return cpu_freq_boost ? 275'000'000u : 260'000'000u;
        case VoltageScale::Vos1:
            return 200'000'000u;
        case VoltageScale::Vos2:
            return 150'000'000u;
        case VoltageScale::Vos3:
            return 85'000'000u;
    }
    return 0u;
}

constexpr uint32_t maxApbHz(VoltageScale vos, bool cpu_freq_boost) {
    return maxAxiHz(vos, cpu_freq_boost) / 2u;
}

struct PllEval {
    bool valid = false;
    ClockError error = ClockError::Ok;
    uint32_t p_hz = 0u;
    uint32_t q_hz = 0u;
    uint32_t r_hz = 0u;
};

constexpr PllEval evaluatePll(uint32_t hse_hz, const PllConfig& pll, bool allow_odd_p1_only) {
    PllEval res{};
    if (!pll.enabled) {
        res.valid = true;
        return res;
    }
    if (pll.m < 1u || pll.m > 63u || pll.n < 4u || pll.n > 512u ||
        pll.p < 1u || pll.p > 128u || pll.q < 1u || pll.q > 128u ||
        pll.r < 1u || pll.r > 128u) {
        res.error = ClockError::InvalidPllConfig;
        return res;
    }
    if (allow_odd_p1_only && pll.p != 1u && (pll.p % 2u) != 0u) {
        res.error = ClockError::InvalidPllConfig;
        return res;
    }
    const uint32_t ref_hz = hse_hz / pll.m;
    if ((hse_hz % pll.m) != 0u || !inputMatchesRange(ref_hz, pll.input_range)) {
        res.error = ClockError::InvalidPllInputRange;
        return res;
    }
    // RM0468: Medium VCO (150-420 MHz) requires 1-2 MHz ref; Wide VCO (192-836 MHz) requires >= 2 MHz ref.
    if (pll.vco_range == PllVcoRange::Medium150To420MHz &&
        pll.input_range != PllInputRange::Range1To2MHz) {
        res.error = ClockError::InvalidPllVcoRange;
        return res;
    }
    if (pll.vco_range == PllVcoRange::Wide192To836MHz &&
        pll.input_range == PllInputRange::Range1To2MHz) {
        res.error = ClockError::InvalidPllVcoRange;
        return res;
    }
    const uint64_t vco_hz = static_cast<uint64_t>(ref_hz) * pll.n;
    if (!vcoMatchesRange(vco_hz, pll.vco_range)) {
        res.error = ClockError::InvalidPllVcoRange;
        return res;
    }
    res.valid = true;
    res.p_hz = pll.p_en ? static_cast<uint32_t>(vco_hz / pll.p) : 0u;
    res.q_hz = pll.q_en ? static_cast<uint32_t>(vco_hz / pll.q) : 0u;
    res.r_hz = pll.r_en ? static_cast<uint32_t>(vco_hz / pll.r) : 0u;
    return res;
}

constexpr uint32_t timerClockFromApb(uint32_t axi_hz, uint32_t apb_hz, uint8_t apb_div) {
    return (apb_div == 1u) ? apb_hz : ((apb_hz * 2u <= axi_hz) ? (apb_hz * 2u) : axi_hz);
}

}  // namespace detail

// Derive STM32H723/H733 (RM0468 Table 16, DEV_ID 0x483) wait states and
// WRHIGHFREQ programming delay from AXI clock and VOS. For STM32H72x/73x,
// WRHIGHFREQ tracks the wait-state row (0..3). Note: at 240 MHz VOS0 both are 3.
constexpr FlashTiming deriveH723FlashTiming(VoltageScale vos, uint32_t axi_hz) {
    if (axi_hz == 0u) {
        return {false, 0u, 0u};
    }
    uint8_t ws = 0u;
    bool ws_valid = false;
    switch (vos) {
        case VoltageScale::Vos0:
            if (axi_hz <= 70'000'000u) { ws = 0u; ws_valid = true; }
            else if (axi_hz <= 140'000'000u) { ws = 1u; ws_valid = true; }
            else if (axi_hz <= 210'000'000u) { ws = 2u; ws_valid = true; }
            else if (axi_hz <= 275'000'000u) { ws = 3u; ws_valid = true; }
            break;
        case VoltageScale::Vos1:
            if (axi_hz <= 67'000'000u) { ws = 0u; ws_valid = true; }
            else if (axi_hz <= 133'000'000u) { ws = 1u; ws_valid = true; }
            else if (axi_hz <= 200'000'000u) { ws = 2u; ws_valid = true; }
            break;
        case VoltageScale::Vos2:
            if (axi_hz <= 50'000'000u) { ws = 0u; ws_valid = true; }
            else if (axi_hz <= 100'000'000u) { ws = 1u; ws_valid = true; }
            else if (axi_hz <= 150'000'000u) { ws = 2u; ws_valid = true; }
            break;
        case VoltageScale::Vos3:
            if (axi_hz <= 35'000'000u) { ws = 0u; ws_valid = true; }
            else if (axi_hz <= 70'000'000u) { ws = 1u; ws_valid = true; }
            else if (axi_hz <= 85'000'000u) { ws = 2u; ws_valid = true; }
            break;
    }
    if (!ws_valid) {
        return {false, 0u, 0u};
    }

    return {true, ws, ws};
}

constexpr ClockValidationResult validateH723ClockPlan(const H723ClockPlan& plan) {
    ClockValidationResult out{};
    if (plan.hse_hz < 4'000'000u || plan.hse_hz > 50'000'000u) {
        out.error = ClockError::InvalidHse;
        return out;
    }
    if (!detail::isValidCoreOrAhbDivider(plan.dividers.d1cpre) ||
        !detail::isValidCoreOrAhbDivider(plan.dividers.hpre) ||
        !detail::isValidApbDivider(plan.dividers.d1ppre) ||
        !detail::isValidApbDivider(plan.dividers.d2ppre1) ||
        !detail::isValidApbDivider(plan.dividers.d2ppre2) ||
        !detail::isValidApbDivider(plan.dividers.d3ppre)) {
        out.error = ClockError::InvalidDivider;
        return out;
    }

    const auto pll1 = detail::evaluatePll(plan.hse_hz, plan.pll1, true);
    if (!pll1.valid) {
        out.error = pll1.error;
        return out;
    }
    const auto pll2 = detail::evaluatePll(plan.hse_hz, plan.pll2, false);
    if (!pll2.valid) {
        out.error = pll2.error;
        return out;
    }
    const auto pll3 = detail::evaluatePll(plan.hse_hz, plan.pll3, false);
    if (!pll3.valid) {
        out.error = pll3.error;
        return out;
    }
    if (!plan.pll1.enabled || !plan.pll1.p_en || pll1.p_hz == 0u) {
        out.error = ClockError::InvalidPllConfig;
        return out;
    }

    out.sysclk_hz = pll1.p_hz;
    out.cpu_hz = out.sysclk_hz / plan.dividers.d1cpre;
    out.axi_hz = out.cpu_hz / plan.dividers.hpre;
    out.apb1_hz = out.axi_hz / plan.dividers.d2ppre1;
    out.apb2_hz = out.axi_hz / plan.dividers.d2ppre2;
    out.apb3_hz = out.axi_hz / plan.dividers.d1ppre;
    out.apb4_hz = out.axi_hz / plan.dividers.d3ppre;
    out.apb1_tim_hz = detail::timerClockFromApb(out.axi_hz, out.apb1_hz, plan.dividers.d2ppre1);
    out.apb2_tim_hz = detail::timerClockFromApb(out.axi_hz, out.apb2_hz, plan.dividers.d2ppre2);

    if (out.cpu_hz > detail::maxCpuHz(plan.vos, plan.cpu_freq_boost)) {
        out.error = ClockError::CpuFreqExceeded;
        return out;
    }
    if (out.axi_hz > detail::maxAxiHz(plan.vos, plan.cpu_freq_boost)) {
        out.error = ClockError::AxiFreqExceeded;
        return out;
    }
    const uint32_t max_apb = detail::maxApbHz(plan.vos, plan.cpu_freq_boost);
    if (out.apb1_hz > max_apb || out.apb2_hz > max_apb ||
        out.apb3_hz > max_apb || out.apb4_hz > max_apb) {
        out.error = ClockError::ApbFreqExceeded;
        return out;
    }

    switch (plan.usb_source) {
        case UsbClockSource::Disabled:
            out.usb_hz = 0u;
            break;
        case UsbClockSource::Pll1Q:
            out.usb_hz = pll1.q_hz;
            if (out.usb_hz != 48'000'000u) {
                out.error = ClockError::InvalidUsbClock;
                return out;
            }
            break;
        case UsbClockSource::Pll3Q:
            out.usb_hz = pll3.q_hz;
            if (out.usb_hz != 48'000'000u) {
                out.error = ClockError::InvalidUsbClock;
                return out;
            }
            break;
        case UsbClockSource::Hsi48:
            out.usb_hz = 48'000'000u;
            break;
    }

    out.flash = deriveH723FlashTiming(plan.vos, out.axi_hz);
    if (!out.flash.valid) {
        out.error = ClockError::InvalidFlashTiming;
        return out;
    }

    out.valid = true;
    return out;
}

}  // namespace stm32_boot
