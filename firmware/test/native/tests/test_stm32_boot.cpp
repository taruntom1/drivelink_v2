#include "doctest.h"

#include "stm32_boot/app_vector.hpp"
#include "stm32_boot/clock_plan.hpp"
#include "stm32_boot/handoff.hpp"
#include "stm32_boot/timer_sample.hpp"
#include "stm32_boot/led_code.hpp"

#include <cstring>
#include <set>

namespace {

using namespace stm32_boot;

constexpr H723ClockPlan makeValidWeAct480Plan() {
    H723ClockPlan plan{};
    plan.hse_hz = 25'000'000u;
    plan.supply = SupplyConfig::Ldo;
    plan.vos = VoltageScale::Vos0;
    plan.cpu_freq_boost = false;
    plan.pll1 = {
        .enabled = true,
        .m = 5u,
        .n = 96u,
        .p = 1u,
        .q = 10u,
        .r = 2u,
        .p_en = true,
        .q_en = true,
        .r_en = false,
        .input_range = PllInputRange::Range4To8MHz,
        .vco_range = PllVcoRange::Wide192To836MHz,
    };
    plan.dividers = {
        .d1cpre = 1u,
        .hpre = 2u,
        .d1ppre = 2u,
        .d2ppre1 = 2u,
        .d2ppre2 = 2u,
        .d3ppre = 2u,
    };
    plan.usb_source = UsbClockSource::Pll1Q;
    return plan;
}

}  // namespace

TEST_CASE("stm32_boot: HandoffBlock rejects power-on garbage, bad version, truncation, and bad CRC") {
    HandoffBlock block{};
    std::memset(&block, 0xA5, sizeof(block));

    CHECK_FALSE(validateHandoff(block));
    CHECK_FALSE(isDfuRequested(block));
    CrashInfo crash{};
    CHECK_FALSE(readCrash(block, crash));
    HandoffBlock decoded{};
    CHECK_FALSE(decodeHandoff(block, decoded));

    initEmptyHandoff(block, 0x12340001u);
    CHECK(validateHandoff(block));
    CHECK(block.reset_flags == 0x12340001u);
    CHECK_FALSE(isDfuRequested(block));
    CHECK_FALSE(readCrash(block, crash));

    // Single-bit flip in payload breaks CRC.
    block.reset_flags ^= 0x00000001u;
    CHECK_FALSE(validateHandoff(block));
    block.reset_flags ^= 0x00000001u;
    CHECK(validateHandoff(block));

    // Version 0 or truncated size is invalid even with recomputed CRC.
    HandoffBlock bad_ver = block;
    bad_ver.version = 0u;
    refreshHandoffCrc(bad_ver);
    CHECK_FALSE(validateHandoff(bad_ver));

    HandoffBlock truncated = block;
    truncated.size = kHandoffV1Size - 4u;
    truncated.crc32 = computeHandoffCrc32(truncated, truncated.size);
    CHECK_FALSE(validateHandoff(truncated));

    HandoffBlock unaligned = block;
    unaligned.size = kHandoffV1Size + 2u;
    CHECK_FALSE(validateHandoff(unaligned));
}

TEST_CASE("stm32_boot: HandoffBlock supports v1 and newer format versions") {
    HandoffBlock v1{};
    initEmptyHandoff(v1, 0x00800000u);
    setDfuRequest(v1);
    CHECK(validateHandoff(v1));
    HandoffBlock decoded{};
    CHECK(decodeHandoff(v1, decoded));
    CHECK(decoded.version == 1u);
    CHECK(decoded.size == kHandoffV1Size);
    CHECK(decoded.reset_flags == 0x00800000u);
    CHECK(isDfuRequested(decoded));

    // Newer v2 block preserves version, size, and trailing reserved words when decoded/updated.
    HandoffBlock v2 = v1;
    v2.version = 2u;
    v2.size = kHandoffV1Size + 16u;
    v2.early_pending = 7u;
    v2.early_failures = 0xCAFEBABEu;
    refreshHandoffCrc(v2);
    CHECK(validateHandoff(v2));
    CHECK(decodeHandoff(v2, decoded));
    CHECK(decoded.version == 2u);
    CHECK(decoded.size == kHandoffV1Size + 16u);
    CHECK(decoded.early_pending == 7u);
    CHECK(decoded.early_failures == 0xCAFEBABEu);
    CHECK(decoded.reset_flags == 0x00800000u);
    CHECK(isDfuRequested(decoded));

    clearDfuRequest(decoded);
    setResetFlags(decoded, 0x00010000u);
    CHECK(validateHandoff(decoded));
    CHECK(decoded.version == 2u);
    CHECK(decoded.size == kHandoffV1Size + 16u);
    CHECK(decoded.early_pending == 7u);
    CHECK(decoded.early_failures == 0xCAFEBABEu);
    CHECK(decoded.reset_flags == 0x00010000u);
    CHECK_FALSE(isDfuRequested(decoded));
}

TEST_CASE("stm32_boot: HandoffBlock DFU request and crash record round-trips") {
    HandoffBlock block{};
    initEmptyHandoff(block, 0x00200000u);

    setDfuRequest(block);
    CHECK(isDfuRequested(block));
    CHECK(block.reset_flags == 0x00200000u);

    clearDfuRequest(block);
    CHECK_FALSE(isDfuRequested(block));
    CHECK(validateHandoff(block));
    CHECK(block.reset_flags == 0x00200000u);

    CrashInfo in{};
    in.reason = CrashReason::UsageFault;
    in.pc = 0x08021234u;
    in.lr = 0x08021001u;
    in.psr = 0x61000000u;
    in.cfsr = 0x00010000u;
    in.hfsr = 0x00000000u;
    in.mmfar = 0x00000000u;
    in.bfar = 0x00000000u;
    in.sp = 0x20001F00u;
    in.extra = 42u;
    recordCrash(block, in);

    CrashInfo out{};
    CHECK(readCrash(block, out));
    CHECK(out.reason == CrashReason::UsageFault);
    CHECK(out.pc == in.pc);
    CHECK(out.lr == in.lr);
    CHECK(out.psr == in.psr);
    CHECK(out.cfsr == in.cfsr);
    CHECK(out.sp == in.sp);
    CHECK(out.extra == in.extra);
    CHECK(block.reset_flags == 0x00200000u);

    clearCrash(block);
    CHECK(validateHandoff(block));
    CHECK_FALSE(readCrash(block, out));
    CHECK(block.reset_flags == 0x00200000u);
}

TEST_CASE("stm32_boot: isValidAppVectorTable validates SP and Thumb reset PC") {
    constexpr MemoryRange ram[] = {
        {0x20000000u, 0x20020000u},
        {0x24000000u, 0x24050000u},
    };
    constexpr uint32_t kAppStart = 0x08020000u;
    constexpr uint32_t kAppEnd = 0x08100000u;

    CHECK(isValidAppVectorTable(0x20002000u, 0x08020401u, ram, 2u, kAppStart, kAppEnd));
    CHECK(isValidAppVectorTable(0x24050000u, 0x080FFFFFu, ram, 2u, kAppStart, kAppEnd));

    CHECK_FALSE(isValidAppVectorTable(0xFFFFFFFFu, 0xFFFFFFFFu, ram, 2u, kAppStart, kAppEnd));
    CHECK_FALSE(isValidAppVectorTable(0x20002004u, 0x08020401u, ram, 2u, kAppStart, kAppEnd));  // 4-byte aligned SP
    CHECK_FALSE(isValidAppVectorTable(0x20000000u, 0x08020401u, ram, 2u, kAppStart, kAppEnd));  // SP at base (empty)
    CHECK_FALSE(isValidAppVectorTable(0x20020008u, 0x08020401u, ram, 2u, kAppStart, kAppEnd));  // SP past DTCM
    CHECK_FALSE(isValidAppVectorTable(0x20002000u, 0x08020400u, ram, 2u, kAppStart, kAppEnd));  // non-Thumb PC
    CHECK_FALSE(isValidAppVectorTable(0x20002000u, 0x08000401u, ram, 2u, kAppStart, kAppEnd));  // PC in loader
    CHECK_FALSE(isValidAppVectorTable(0x20002000u, 0x08100001u, ram, 2u, kAppStart, kAppEnd));  // PC past flash
}

TEST_CASE("stm32_boot: LED codes give distinct patterns per fault handler") {
    std::set<uint8_t> counts;
    for (LedCode code : {
             LedCode::HealthyHeartbeat,
             LedCode::LoaderNoValidApp,
             LedCode::ClockInitFail,
             LedCode::CrashHardFault,
             LedCode::CrashMemManage,
             LedCode::CrashBusFault,
             LedCode::CrashUsageFault,
             LedCode::CrashWatchdog,
             LedCode::CrashOther,
         }) {
        CHECK(counts.insert(blinkCountForCode(code)).second);
    }

    CHECK(ledCodeForCrash(CrashReason::HardFault) == LedCode::CrashHardFault);
    CHECK(ledCodeForCrash(CrashReason::MemManage) == LedCode::CrashMemManage);
    CHECK(ledCodeForCrash(CrashReason::BusFault) == LedCode::CrashBusFault);
    CHECK(ledCodeForCrash(CrashReason::UsageFault) == LedCode::CrashUsageFault);
    CHECK(ledCodeForCrash(CrashReason::Watchdog) == LedCode::CrashWatchdog);
    CHECK(ledCodeForCrash(CrashReason::ClockInitFail) == LedCode::ClockInitFail);
    CHECK(ledCodeForCrash(CrashReason::Assert) == LedCode::CrashOther);
    CHECK(ledCodeForCrash(CrashReason::UnexpectedException) == LedCode::CrashOther);

    // computeUnstackedSp accounts for basic (32 B) vs FPU (104 B) frame and xPSR bit-9 padding.
    CHECK(computeUnstackedSp(0x20001000u, 0xFFFFFFFDu, 0x01000000u) == 0x20001020u);
    CHECK(computeUnstackedSp(0x20001000u, 0xFFFFFFFDu, 0x01000200u) == 0x20001024u);
    CHECK(computeUnstackedSp(0x20001000u, 0xFFFFFFEDu, 0x01000000u) == 0x20001068u);
    CHECK(computeUnstackedSp(0x20001000u, 0xFFFFFFEDu, 0x01000200u) == 0x2000106Cu);

    // Healthy heartbeat: on at t=0, off at t=200.
    CHECK(ledStateAt(LedCode::HealthyHeartbeat, 0u));
    CHECK_FALSE(ledStateAt(LedCode::HealthyHeartbeat, 200u));

    // CrashUsageFault = 7 blinks (7 * 300 ms = 2100 ms burst + 1100 ms pause).
    CHECK(ledStateAt(LedCode::CrashUsageFault, 50u));
    CHECK_FALSE(ledStateAt(LedCode::CrashUsageFault, 200u));
    CHECK(ledStateAt(LedCode::CrashUsageFault, 6u * 300u + 50u));
    CHECK_FALSE(ledStateAt(LedCode::CrashUsageFault, 7u * 300u + 50u));
}

TEST_CASE("stm32_boot: H723ClockPlan validates 480 MHz VOS0 and rejects invalid trees") {
    constexpr auto valid = validateH723ClockPlan(makeValidWeAct480Plan());
    static_assert(valid.valid);
    static_assert(valid.sysclk_hz == 480'000'000u);
    static_assert(valid.cpu_hz == 480'000'000u);
    static_assert(valid.axi_hz == 240'000'000u);
    static_assert(valid.apb1_hz == 120'000'000u);
    static_assert(valid.apb2_hz == 120'000'000u);
    static_assert(valid.apb3_hz == 120'000'000u);
    static_assert(valid.apb4_hz == 120'000'000u);
    static_assert(valid.apb1_tim_hz == 240'000'000u);
    static_assert(valid.apb2_tim_hz == 240'000'000u);
    static_assert(valid.usb_hz == 48'000'000u);
    static_assert(valid.flash.valid);
    static_assert(valid.flash.wait_states == 3u);
    static_assert(valid.flash.wrhighfreq == 3u);

    CHECK(valid.valid);

    // VOS1 cannot run CPU at 480 MHz (400 MHz limit).
    auto vos1_over = makeValidWeAct480Plan();
    vos1_over.vos = VoltageScale::Vos1;
    CHECK_FALSE(validateH723ClockPlan(vos1_over).valid);
    CHECK(validateH723ClockPlan(vos1_over).error == ClockError::CpuFreqExceeded);

    // 960 MHz VCO exceeds 836 MHz wide VCO limit.
    auto vco_over = makeValidWeAct480Plan();
    vco_over.pll1.n = 192u;
    vco_over.pll1.p = 2u;
    vco_over.pll1.q = 20u;
    CHECK(validateH723ClockPlan(vco_over).error == ClockError::InvalidPllVcoRange);

    // Wrong PLL input range for 5 MHz ref.
    auto bad_in = makeValidWeAct480Plan();
    bad_in.pll1.input_range = PllInputRange::Range2To4MHz;
    CHECK(validateH723ClockPlan(bad_in).error == ClockError::InvalidPllInputRange);

    // Wide VCO rejects Range1To2MHz; Medium VCO rejects >= 2 MHz input range.
    auto bad_wide = makeValidWeAct480Plan();
    bad_wide.pll1.m = 25u;  // 1 MHz ref
    bad_wide.pll1.n = 480u;
    bad_wide.pll1.input_range = PllInputRange::Range1To2MHz;
    bad_wide.pll1.vco_range = PllVcoRange::Wide192To836MHz;
    CHECK(validateH723ClockPlan(bad_wide).error == ClockError::InvalidPllVcoRange);

    auto bad_med = makeValidWeAct480Plan();
    bad_med.pll1.vco_range = PllVcoRange::Medium150To420MHz;
    bad_med.pll1.n = 60u;
    CHECK(validateH723ClockPlan(bad_med).error == ClockError::InvalidPllVcoRange);

    // HSE limit allows 50 MHz (DS13313) and rejects 51 MHz.
    auto hse50 = makeValidWeAct480Plan();
    hse50.hse_hz = 50'000'000u;
    hse50.pll1.m = 10u;  // 5 MHz ref
    CHECK(validateH723ClockPlan(hse50).valid);
    auto hse51 = hse50;
    hse51.hse_hz = 51'000'000u;
    CHECK(validateH723ClockPlan(hse51).error == ClockError::InvalidHse);

    // USB clock not exactly 48 MHz.
    auto bad_usb = makeValidWeAct480Plan();
    bad_usb.pll1.q = 12u;
    CHECK(validateH723ClockPlan(bad_usb).error == ClockError::InvalidUsbClock);

    // Odd PLL1 P != 1 is invalid on STM32H7.
    auto odd_p = makeValidWeAct480Plan();
    odd_p.pll1.p = 3u;
    CHECK(validateH723ClockPlan(odd_p).error == ClockError::InvalidPllConfig);

    // Flash timing table checks across VOS0..VOS3 (RM0468 Table 16: WRHIGHFREQ == wait_states).
    CHECK(deriveH723FlashTiming(VoltageScale::Vos0, 70'000'000u).wait_states == 0u);
    CHECK(deriveH723FlashTiming(VoltageScale::Vos0, 70'000'000u).wrhighfreq == 0u);
    CHECK(deriveH723FlashTiming(VoltageScale::Vos0, 140'000'000u).wait_states == 1u);
    CHECK(deriveH723FlashTiming(VoltageScale::Vos0, 140'000'000u).wrhighfreq == 1u);
    CHECK(deriveH723FlashTiming(VoltageScale::Vos0, 210'000'000u).wait_states == 2u);
    CHECK(deriveH723FlashTiming(VoltageScale::Vos0, 210'000'000u).wrhighfreq == 2u);
    CHECK(deriveH723FlashTiming(VoltageScale::Vos0, 240'000'000u).wait_states == 3u);
    CHECK(deriveH723FlashTiming(VoltageScale::Vos0, 240'000'000u).wrhighfreq == 3u);
    CHECK(deriveH723FlashTiming(VoltageScale::Vos1, 200'000'000u).wait_states == 2u);
    CHECK(deriveH723FlashTiming(VoltageScale::Vos1, 200'000'000u).wrhighfreq == 2u);
    CHECK_FALSE(deriveH723FlashTiming(VoltageScale::Vos1, 201'000'000u).valid);
    CHECK(deriveH723FlashTiming(VoltageScale::Vos2, 150'000'000u).wait_states == 2u);
    CHECK(deriveH723FlashTiming(VoltageScale::Vos2, 150'000'000u).wrhighfreq == 2u);
    CHECK(deriveH723FlashTiming(VoltageScale::Vos3, 85'000'000u).wait_states == 2u);
    CHECK(deriveH723FlashTiming(VoltageScale::Vos3, 85'000'000u).wrhighfreq == 2u);
}

TEST_CASE("stm32_boot: the third consecutive early failure holds in recovery") {
    stm32_boot::HandoffBlock block{};
    stm32_boot::initEmptyHandoff(block, 0);
    CHECK_FALSE(stm32_boot::countStartupFailure(block, false));
    for (uint32_t n = 1; n <= stm32_boot::kEarlyFailureLimit; ++n) {
        stm32_boot::markStartupPending(block);
        stm32_boot::HandoffBlock copied{};
        REQUIRE(stm32_boot::decodeHandoff(block, copied));
        block = copied;
        CHECK(stm32_boot::countStartupFailure(block, true) == (n == stm32_boot::kEarlyFailureLimit));
        CHECK(block.early_failures == n);
        CHECK(stm32_boot::validateHandoff(block));
    }
    CHECK_FALSE(stm32_boot::countStartupFailure(block, false));
    stm32_boot::markStartupPending(block);
    CHECK_FALSE(stm32_boot::countStartupFailure(block, true));
    stm32_boot::markStartupPending(block);
    stm32_boot::markStartupHealthy(block);
    CHECK_FALSE(stm32_boot::countStartupFailure(block, true));
    CHECK(block.early_failures == 0);
}

TEST_CASE("stm32_boot: clock samples extend across an unhandled TIM6 wrap") {
    using stm32_boot::extendedTimerUs;
    CHECK(extendedTimerUs(0, 65535, false) == 65535);
    CHECK(extendedTimerUs(0, 0, true) == 65536);
    CHECK(extendedTimerUs(1, 1, false) == 65537);
    CHECK(extendedTimerUs(65536, 0, false) == (int64_t{1} << 32));
}
