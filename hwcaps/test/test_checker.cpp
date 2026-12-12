#include "doctest.h"

#include <array>

#include "core_os/realtime.hpp"
#include "drivelink/hwcaps/checker.hpp"
#include "drivelink/hwcaps/claims.hpp"
#include "drivelink/hwcaps/registry.hpp"

using namespace drivelink::hwcaps;

namespace {

constexpr std::array<PinOverlay, 17> kTestS3Overlays{{
    {19U, pin_flag::kReserved, "USB_D-"},
    {20U, pin_flag::kReserved, "USB_D+"},
    {26U, pin_flag::kReserved, "FLASH"},
    {27U, pin_flag::kReserved, "FLASH"},
    {28U, pin_flag::kReserved, "FLASH"},
    {29U, pin_flag::kReserved, "FLASH"},
    {30U, pin_flag::kReserved, "FLASH"},
    {31U, pin_flag::kReserved, "FLASH"},
    {32U, pin_flag::kReserved, "FLASH"},
    {33U, pin_flag::kReserved, "PSRAM"},
    {34U, pin_flag::kReserved, "PSRAM"},
    {35U, pin_flag::kReserved, "PSRAM"},
    {36U, pin_flag::kReserved, "PSRAM"},
    {37U, pin_flag::kReserved, "PSRAM"},
    {43U, pin_flag::kLinkOnly, "UART0_TX"},
    {44U, pin_flag::kLinkOnly, "UART0_RX"},
    {0U, pin_flag::kStrap | pin_flag::kUnsafeAtReset, "BOOT"},
}};

const Board kTestS3Board{
    BoardId::Esp32s3Devkit,
    "test_s3",
    &kMcuEsp32s3,
    LinkTransport::Uart,
    43U,
    44U,
    48U,
    1U,
    kTestS3Overlays,
};

constexpr std::array<PinOverlay, 6> kTestH7Overlays{{
    {stm32Pin('A', 11), pin_flag::kReserved, "USB_DM"},
    {stm32Pin('A', 12), pin_flag::kReserved, "USB_DP"},
    {stm32Pin('A', 13), pin_flag::kReserved, "SWDIO"},
    {stm32Pin('A', 14), pin_flag::kReserved, "SWCLK"},
    {stm32Pin('A', 15), pin_flag::kUnsafeAtReset, "JTDI"},
    {stm32Pin('C', 0), pin_flag::kInputOnly, "IN_ONLY_TEST"},
}};

const Board kTestH7Board{
    BoardId::WeactMiniStm32h723,
    "test_h7",
    &kMcuStm32h723vgtx,
    LinkTransport::UsbCdc,
    kNoPin,
    kNoPin,
    stm32Pin('E', 3),
    2U,
    kTestH7Overlays,
};

} // namespace

TEST_CASE("hwcaps checker: pin flags, existence, extra reserved, and link pins")
{
    CHECK_FALSE(isModulePinAllowed(kTestS3Board, 19U));
    CHECK_FALSE(isModulePinAllowed(kTestS3Board, 22U));
    CHECK_FALSE(isModulePinAllowed(kTestS3Board, 43U));
    CHECK(isModulePinAllowed(kTestS3Board, 1U));
    CHECK(isLinkPinAllowed(kTestS3Board, 43U));
    CHECK_FALSE(isLinkPinAllowed(kTestS3Board, 19U));

    CHECK(isValidUartLink(kTestS3Board, 43U, 44U));
    CHECK_FALSE(isValidUartLink(kTestS3Board, 43U, 43U));
    CHECK_FALSE(isValidUartLink(kTestS3Board, 19U, 44U));
    CHECK_FALSE(isValidUartLink(kTestS3Board, 22U, 44U));

    // Missing pin -> NoSuchPin.
    const std::array c_missing{PinClaimRequest{22U, PinFunction::GpioOut}};
    CHECK(checkInstance(kTestS3Board, {0U, c_missing}).conflict == ConflictKind::NoSuchPin);

    // Reserved & LinkOnly -> PinReserved.
    const std::array c_reserved{PinClaimRequest{26U, PinFunction::GpioOut}};
    CHECK(checkInstance(kTestS3Board, {0U, c_reserved}).conflict == ConflictKind::PinReserved);
    const std::array c_link{PinClaimRequest{43U, PinFunction::GpioOut}};
    CHECK(checkInstance(kTestS3Board, {0U, c_link}).conflict == ConflictKind::PinReserved);

    // Extra reserved pins (active UART link pins).
    CheckOptions opts;
    opts.extra_reserved_pins.insert(17U);
    opts.extra_reserved_pins.insert(18U);
    const std::array c_extra{PinClaimRequest{17U, PinFunction::GpioOut}};
    CHECK(checkInstance(kTestS3Board, {0U, c_extra}, opts).conflict == ConflictKind::PinReserved);

    // UnsafeAtReset blocks outputs, allows inputs.
    const std::array c_unsafe_out{PinClaimRequest{0U, PinFunction::GpioOut}};
    CHECK(checkInstance(kTestS3Board, {0U, c_unsafe_out}).conflict == ConflictKind::UnsafeAtReset);
    const std::array c_unsafe_in{PinClaimRequest{0U, PinFunction::EncoderA, 1U, PeripheralKind::Pcnt, 0U}};
    CHECK(checkInstance(kTestS3Board, {0U, c_unsafe_in}).ok());

    // InputOnly blocks outputs, allows inputs.
    const std::array c_in_only_out{PinClaimRequest{stm32Pin('C', 0), PinFunction::GpioOut}};
    CHECK(checkInstance(kTestH7Board, {0U, c_in_only_out}).conflict == ConflictKind::InputOnly);
    const std::array c_in_only_in{PinClaimRequest{stm32Pin('C', 0), PinFunction::GpioIn}};
    CHECK(checkInstance(kTestH7Board, {0U, c_in_only_in}).ok());

    // kNoPin claims are skipped.
    const std::array c_optional{PinClaimRequest{kNoPin, PinFunction::GpioOut}, PinClaimRequest{1U, PinFunction::GpioOut}};
    CHECK(checkInstance(kTestS3Board, {0U, c_optional}).ok());

    // Intra-instance duplicate pin -> PinConflict.
    const std::array c_dup{PinClaimRequest{1U, PinFunction::MotorPwm}, PinClaimRequest{1U, PinFunction::GpioOut}};
    CHECK(checkInstance(kTestS3Board, {0U, c_dup}).conflict == ConflictKind::PinConflict);
}

TEST_CASE("hwcaps checker: ESP32-S3 pooled limits, explicit units, and LEDC freq timers")
{
    // 6 MCPWM motors fit; 7th hits PoolExhausted when unit is auto.
    std::array<std::array<PinClaimRequest, 2>, 7> motor_claims{};
    std::array<InstanceRequest, 7> motor_insts{};
    for (uint8_t i = 0; i < 7U; ++i) {
        const uint8_t p1 = static_cast<uint8_t>(1U + 2U * i);
        const uint8_t p2 = static_cast<uint8_t>(2U + 2U * i);
        motor_claims[i] = {{{p1, PinFunction::MotorPwm, 0U, PeripheralKind::Mcpwm, kNoUnit, kNoUnit, 25000U},
                            {p2, PinFunction::GpioOut}}};
        motor_insts[i] = InstanceRequest{i, motor_claims[i]};
    }
    std::array<CheckResult, 7> out{};
    CHECK(checkLayout(kTestS3Board, motor_insts, out) == 1U);
    for (size_t i = 0; i < 6U; ++i) {
        CHECK(out[i].ok());
    }
    CHECK(out[6].conflict == ConflictKind::PoolExhausted);

    // Explicit unit out of range -> InvalidUnit; explicit unit collision -> UnitBusy.
    const std::array bad_unit{PinClaimRequest{1U, PinFunction::MotorPwm, 0U, PeripheralKind::Mcpwm, 6U}};
    CHECK(checkInstance(kTestS3Board, {0U, bad_unit}).conflict == ConflictKind::InvalidUnit);

    const std::array m0{PinClaimRequest{1U, PinFunction::MotorPwm, 0U, PeripheralKind::Mcpwm, 2U}};
    const std::array m1{PinClaimRequest{2U, PinFunction::MotorPwm, 0U, PeripheralKind::Mcpwm, 2U}};
    const std::array two_motors{InstanceRequest{0U, m0}, InstanceRequest{1U, m1}};
    std::array<CheckResult, 2> out2{};
    CHECK(checkLayout(kTestS3Board, two_motors, out2) == 1U);
    CHECK(out2[0].ok());
    CHECK(out2[1].conflict == ConflictKind::UnitBusy);
    CHECK(out2[1].conflict_with_instance == 0U);

    // LEDC: two servos on timer 0 at 50 Hz ok; 3rd on timer 0 at 100 Hz -> FrequencyConflict (D-70).
    const std::array s0{PinClaimRequest{1U, PinFunction::ServoPwm, 0U, PeripheralKind::Ledc, 0U, 0U, 50U}};
    const std::array s1{PinClaimRequest{2U, PinFunction::ServoPwm, 0U, PeripheralKind::Ledc, 1U, 0U, 50U}};
    const std::array s2{PinClaimRequest{3U, PinFunction::ServoPwm, 0U, PeripheralKind::Ledc, 2U, 0U, 100U}};
    const std::array s3{PinClaimRequest{4U, PinFunction::ServoPwm, 0U, PeripheralKind::Ledc, 2U, 1U, 100U}};
    const std::array servos{InstanceRequest{0U, s0}, InstanceRequest{1U, s1}, InstanceRequest{2U, s2},
                            InstanceRequest{3U, s3}};
    std::array<CheckResult, 4> sout{};
    CHECK(checkLayout(kTestS3Board, servos, sout) == 1U);
    CHECK(sout[0].ok());
    CHECK(sout[1].ok());
    CHECK(sout[2].conflict == ConflictKind::FrequencyConflict);
    CHECK(sout[2].conflict_with_instance == 0U);
    // Failed s2 must not reserve pin 3 or unit 2, so s3 (timer 1 at 100 Hz) succeeds.
    CHECK(sout[3].ok());
}

TEST_CASE("hwcaps checker: STM32 fixed-AF shared timers, encoders, buses, and conflict kinds")
{
    // PA8 = TIM1_CH1, PA9 = TIM1_CH2, PA10 = TIM1_CH3.
    const std::array pwm_a8{PinClaimRequest{stm32Pin('A', 8), PinFunction::MotorPwm, 0U, PeripheralKind::Timer, 1U,
                                            kNoUnit, 25000U},
                            PinClaimRequest{stm32Pin('B', 0), PinFunction::GpioOut}};
    const std::array pwm_a9_same{PinClaimRequest{stm32Pin('A', 9), PinFunction::MotorPwm, 0U, PeripheralKind::Timer, 1U,
                                                 kNoUnit, 25000U}};
    const std::array pwm_a10_diff_freq{PinClaimRequest{stm32Pin('A', 10), PinFunction::ServoPwm, 0U,
                                                       PeripheralKind::Timer, 1U, kNoUnit, 50U}};

    // TooManyClaims when an instance exceeds kMaxPinsPerInstance.
    {
        std::array<PinClaimRequest, kMaxPinsPerInstance + 1U> too_many{};
        CHECK(checkInstance(kTestH7Board, {0U, too_many}).conflict == ConflictKind::TooManyClaims);
    }

    // Shared timer at same frequency succeeds (D-67), different frequency fails FrequencyConflict.
    {
        const std::array insts{InstanceRequest{0U, pwm_a8}, InstanceRequest{1U, pwm_a9_same},
                               InstanceRequest{2U, pwm_a10_diff_freq}};
        std::array<CheckResult, 3> out{};
        CHECK(checkLayout(kTestH7Board, insts, out) == 1U);
        CHECK(out[0].ok());
        CHECK(out[1].ok());
        CHECK(out[2].conflict == ConflictKind::FrequencyConflict);
        CHECK(out[2].conflict_with_instance == 0U);
    }

    // Two channels on same timer with explicit channel collision via resolved vs another pin on CH1 (PE9 = TIM1_CH1).
    {
        const std::array pe9_ch1{PinClaimRequest{stm32Pin('E', 9), PinFunction::MotorPwm, 0U, PeripheralKind::Timer, 1U,
                                                 kNoUnit, 25000U}};
        const std::array insts{InstanceRequest{0U, pwm_a8}, InstanceRequest{1U, pe9_ch1}};
        std::array<CheckResult, 2> out{};
        CHECK(checkLayout(kTestH7Board, insts, out) == 1U);
        CHECK(out[0].ok());
        CHECK(out[1].conflict == ConflictKind::ChannelConflict);
        CHECK(out[1].conflict_with_instance == 0U);
    }

    // Encoder group: PA6 (TIM3_CH1) + PA7 (TIM3_CH2) ok, and TIM3 becomes UnitBusy for PWM on PB0 (TIM3_CH3).
    {
        const std::array enc3{PinClaimRequest{stm32Pin('A', 6), PinFunction::EncoderA, 1U, PeripheralKind::Timer, 3U},
                              PinClaimRequest{stm32Pin('A', 7), PinFunction::EncoderB, 1U, PeripheralKind::Timer, 3U}};
        const std::array pwm_b0_tim3{PinClaimRequest{stm32Pin('B', 0), PinFunction::MotorPwm, 0U, PeripheralKind::Timer,
                                                     3U, kNoUnit, 20000U}};
        const std::array insts{InstanceRequest{0U, enc3}, InstanceRequest{1U, pwm_b0_tim3}};
        std::array<CheckResult, 2> out{};
        CHECK(checkLayout(kTestH7Board, insts, out) == 1U);
        CHECK(out[0].ok());
        CHECK(out[1].conflict == ConflictKind::UnitBusy);
        CHECK(out[1].conflict_with_instance == 0U);
    }

    // Encoder pins on different timers with group=1 -> GroupMismatch.
    {
        const std::array bad_enc{PinClaimRequest{stm32Pin('A', 8), PinFunction::EncoderA, 1U},
                                 PinClaimRequest{stm32Pin('B', 3), PinFunction::EncoderB, 1U}};
        CHECK(checkInstance(kTestH7Board, {0U, bad_enc}).conflict == ConflictKind::GroupMismatch);
    }

    // PinFunction vs UnitPinMismatch: PA10 supports MotorPwm on TIM1, not TIM2; PA12 has no MotorPwm at all.
    {
        const std::array wrong_unit{PinClaimRequest{stm32Pin('A', 10), PinFunction::MotorPwm, 0U, PeripheralKind::Timer,
                                                    2U}};
        CHECK(checkInstance(kTestH7Board, {0U, wrong_unit}).conflict == ConflictKind::UnitPinMismatch);

        const std::array no_pwm{PinClaimRequest{stm32Pin('C', 13), PinFunction::MotorPwm}};
        CHECK(checkInstance(kTestH7Board, {0U, no_pwm}).conflict == ConflictKind::PinFunction);
    }

    // I2C1 group coherence + ResolvedPin AF output: PB8 (SCL) + PB9 (SDA) resolve to I2C1 AF4.
    {
        const std::array i2c1{PinClaimRequest{stm32Pin('B', 9), PinFunction::I2cSda, 1U, PeripheralKind::I2c, 1U},
                              PinClaimRequest{stm32Pin('B', 8), PinFunction::I2cScl, 1U, PeripheralKind::I2c, 1U}};
        std::array<ResolvedPin, 2> resolved{};
        const CheckResult r = checkInstance(kTestH7Board, {0U, i2c1}, {}, resolved);
        REQUIRE(r.ok());
        CHECK(resolved[0].peripheral == PeripheralKind::I2c);
        CHECK(resolved[0].unit == 1U);
        CHECK(resolved[0].alt_func == 4U);
        CHECK(resolved[1].unit == 1U);
        CHECK(resolved[1].alt_func == 4U);
    }

    // SPI1 group (PB3 SCLK, PB4 MISO, PD7 MOSI) + GPIO CS.
    {
        const std::array spi1{PinClaimRequest{stm32Pin('B', 3), PinFunction::SpiSclk, 1U, PeripheralKind::Spi, 1U},
                              PinClaimRequest{stm32Pin('B', 4), PinFunction::SpiMiso, 1U, PeripheralKind::Spi, 1U},
                              PinClaimRequest{stm32Pin('D', 7), PinFunction::SpiMosi, 1U, PeripheralKind::Spi, 1U},
                              PinClaimRequest{stm32Pin('D', 6), PinFunction::GpioOut}};
        std::array<ResolvedPin, 4> resolved{};
        const CheckResult r = checkInstance(kTestH7Board, {0U, spi1}, {}, resolved);
        REQUIRE(r.ok());
        CHECK(resolved[0].alt_func == 5U);
        CHECK(resolved[3].peripheral == PeripheralKind::Gpio);
    }

    // STM32 SPI master with software-driven SpiCs pins in the SPI group: arbitrary output GPIOs work.
    {
        CheckOptions strict;
        strict.require_explicit_units = true;
        const std::array spi1_cs{PinClaimRequest{stm32Pin('B', 3), PinFunction::SpiSclk, 1U, PeripheralKind::None, 1U},
                                 PinClaimRequest{stm32Pin('B', 4), PinFunction::SpiMiso, 1U, PeripheralKind::None, 1U},
                                 PinClaimRequest{stm32Pin('D', 7), PinFunction::SpiMosi, 1U, PeripheralKind::None, 1U},
                                 PinClaimRequest{stm32Pin('D', 6), PinFunction::SpiCs, 1U, PeripheralKind::None, 1U},
                                 PinClaimRequest{stm32Pin('D', 5), PinFunction::SpiCs, 1U, PeripheralKind::None, 1U},
                                 PinClaimRequest{stm32Pin('D', 4), PinFunction::SpiCs, 1U, PeripheralKind::None, 1U},
                                 PinClaimRequest{stm32Pin('D', 3), PinFunction::SpiCs, 1U, PeripheralKind::None, 1U}};
        std::array<ResolvedPin, 7> resolved{};
        const CheckResult r = checkInstance(kTestH7Board, {0U, spi1_cs}, strict, resolved);
        REQUIRE(r.ok());
        CHECK(resolved[3].peripheral == PeripheralKind::Spi);
        CHECK(resolved[3].unit == 1U);
        CHECK(resolved[3].alt_func == kNoAltFunc);

        const std::array unsafe_cs{PinClaimRequest{stm32Pin('B', 3), PinFunction::SpiSclk, 1U, PeripheralKind::None, 1U},
                                   PinClaimRequest{stm32Pin('A', 15), PinFunction::SpiCs, 1U, PeripheralKind::None, 1U}};
        CHECK(checkInstance(kTestH7Board, {0U, unsafe_cs}, strict).conflict == ConflictKind::UnsafeAtReset);
    }
}

TEST_CASE("hwcaps checker: ESP32-S3 SPI per-unit chip-select capacity (SPI2=6, SPI3=3)")
{
    CheckOptions strict;
    strict.require_explicit_units = true;

    const auto makeSpi = [](uint8_t unit, size_t cs_count) {
        std::array<PinClaimRequest, kMaxPinsPerInstance> claims{};
        claims[0] = {1U, PinFunction::SpiSclk, 1U, PeripheralKind::None, unit};
        claims[1] = {2U, PinFunction::SpiMosi, 1U, PeripheralKind::None, unit};
        claims[2] = {4U, PinFunction::SpiMiso, 1U, PeripheralKind::None, unit};
        for (size_t i = 0; i < cs_count; ++i) {
            claims[3U + i] = {static_cast<uint8_t>(5U + i), PinFunction::SpiCs, 1U, PeripheralKind::None, unit};
        }
        return std::pair{claims, 3U + cs_count};
    };

    // SPI2 supports up to 6 CS lines; 7th fails CsLimit.
    {
        const auto [ok_claims, ok_n] = makeSpi(2U, 6U);
        CHECK(checkInstance(kTestS3Board, {0U, std::span(ok_claims.data(), ok_n)}, strict).ok());
        const auto [bad_claims, bad_n] = makeSpi(2U, 7U);
        const CheckResult r = checkInstance(kTestS3Board, {0U, std::span(bad_claims.data(), bad_n)}, strict);
        CHECK(r.conflict == ConflictKind::CsLimit);
        CHECK(r.claim_index == 9U);
        CHECK(r.peripheral == PeripheralKind::Spi);
        CHECK(r.unit == 2U);
    }

    // SPI3 supports 3 CS lines; 4th fails CsLimit.
    {
        const auto [ok_claims, ok_n] = makeSpi(3U, 3U);
        CHECK(checkInstance(kTestS3Board, {0U, std::span(ok_claims.data(), ok_n)}, strict).ok());
        const auto [bad_claims, bad_n] = makeSpi(3U, 4U);
        const CheckResult r = checkInstance(kTestS3Board, {0U, std::span(bad_claims.data(), bad_n)}, strict);
        CHECK(r.conflict == ConflictKind::CsLimit);
        CHECK(r.claim_index == 6U);
        CHECK(r.peripheral == PeripheralKind::Spi);
        CHECK(r.unit == 3U);
    }
}

namespace {

// A GPIO-matrix MCU with more I2C units than the layout can hold, so the
// kMaxUnitClaims limit is reachable.
constexpr size_t kWidePins = 140;

constexpr std::array<PinDesc, kWidePins> makeWidePins()
{
    std::array<PinDesc, kWidePins> pins{};
    for (size_t i = 0; i < kWidePins; ++i) {
        pins[i].code = static_cast<uint8_t>(i);
        pins[i].name = "P";
    }
    return pins;
}

constexpr std::array<PinDesc, kWidePins> kWidePinTable = makeWidePins();
constexpr std::array<PeripheralPool, 2> kWidePools{{{PeripheralKind::I2c, 0U, 100U, 0U, 0U, true},
                                                     {PeripheralKind::Ledc, 0U, 100U, 0U, 40U, true}}};

const Mcu kWideMcu{McuKind::Unknown, "wide", 1U, 0U, 0U, true, 0U, kWidePinTable, kWidePools};
const Board kWideBoard{BoardId::Unknown, "wide", &kWideMcu, LinkTransport::None, kNoPin, kNoPin, kNoPin, 0U, {}};

/// An I2C bus on pins `(2 * unit, 2 * unit + 1)` and the given unit.
constexpr std::array<PinClaimRequest, 2> i2cBus(uint8_t unit, uint8_t group = 1U)
{
    return {{{static_cast<uint8_t>(2U * unit), PinFunction::I2cSda, group, PeripheralKind::I2c, unit},
             {static_cast<uint8_t>(2U * unit + 1U), PinFunction::I2cScl, group, PeripheralKind::I2c, unit}}};
}

} // namespace

TEST_CASE("hwcaps checker: the unit limit counts every new unit of the instance")
{
    constexpr size_t kFull = kMaxUnitClaims - 1U;
    std::array<std::array<PinClaimRequest, 2>, kFull> buses{};
    std::array<InstanceRequest, kFull + 1U> insts{};
    for (size_t i = 0; i < kFull; ++i) {
        buses[i] = i2cBus(static_cast<uint8_t>(i));
        insts[i] = InstanceRequest{static_cast<uint8_t>(i), buses[i]};
    }
    std::array<CheckResult, kFull + 1U> out{};

    SUBCASE("one more unit fills the layout")
    {
        const auto last = i2cBus(static_cast<uint8_t>(kFull));
        insts[kFull] = InstanceRequest{static_cast<uint8_t>(kFull), last};
        CHECK(checkLayout(kWideBoard, insts, out) == 0U);
    }
    SUBCASE("two new units at 63 are refused, not written past the table")
    {
        const auto a = i2cBus(static_cast<uint8_t>(kFull), 1U);
        const auto b = i2cBus(static_cast<uint8_t>(kFull + 1U), 2U);
        const std::array two{a[0], a[1], b[0], b[1]};
        insts[kFull] = InstanceRequest{static_cast<uint8_t>(kFull), two};
        CHECK(checkLayout(kWideBoard, insts, out) == 1U);
        CHECK(out[kFull].conflict == ConflictKind::TooManyClaims);
        CHECK(out[kFull].claim_index == 2U);
    }
}

TEST_CASE("hwcaps checker: a full frequency table is refused, not dropped")
{
    std::array<std::array<PinClaimRequest, 1>, kMaxFreqClaims + 1U> servos{};
    std::array<InstanceRequest, kMaxFreqClaims + 1U> insts{};
    for (uint8_t i = 0; i <= kMaxFreqClaims; ++i) {
        servos[i] = {{{i, PinFunction::ServoPwm, 0U, PeripheralKind::None, i, i, 50U}}};
        insts[i] = InstanceRequest{i, servos[i]};
    }
    std::array<CheckResult, kMaxFreqClaims + 1U> out{};
    CHECK(checkLayout(kWideBoard, insts, out) == 1U);
    CHECK(out[kMaxFreqClaims - 1U].ok());
    CHECK(out[kMaxFreqClaims].conflict == ConflictKind::TooManyClaims);
    CHECK(out[kMaxFreqClaims].unit == kMaxFreqClaims);

    // A timer already in the table still takes another channel.
    servos[kMaxFreqClaims][0].sub_unit = 0U;
    CHECK(checkLayout(kWideBoard, insts, out) == 0U);
}

TEST_CASE("hwcaps checker: explicit units are required when asked (D-87)")
{
    CheckOptions strict;
    strict.require_explicit_units = true;

    // An S3 motor without its MCPWM unit: picked by default, refused when strict.
    const std::array no_unit{PinClaimRequest{1U, PinFunction::MotorPwm, 0U, PeripheralKind::None, kNoUnit, kNoUnit,
                                             25000U}};
    CHECK(checkInstance(kTestS3Board, {0U, no_unit}).ok());
    const CheckResult r = checkInstance(kTestS3Board, {0U, no_unit}, strict);
    CHECK(r.conflict == ConflictKind::UnitRequired);
    CHECK(r.peripheral == PeripheralKind::Mcpwm);
    CHECK(r.pin == 1U);

    // An LEDC channel needs its timer too.
    const std::array no_timer{PinClaimRequest{1U, PinFunction::ServoPwm, 0U, PeripheralKind::None, 3U, kNoUnit, 50U}};
    CHECK(checkInstance(kTestS3Board, {0U, no_timer}, strict).conflict == ConflictKind::UnitRequired);
    const std::array servo{PinClaimRequest{1U, PinFunction::ServoPwm, 0U, PeripheralKind::None, 3U, 1U, 50U}};
    std::array<ResolvedPin, 1> res{};
    REQUIRE(checkInstance(kTestS3Board, {0U, servo}, strict, res).ok());
    CHECK(res[0].peripheral == PeripheralKind::Ledc);
    CHECK(res[0].unit == 3U);
    CHECK(res[0].sub_unit == 1U);

    // An encoder group on a named PCNT unit; plain GPIO claims need no unit.
    const std::array enc{PinClaimRequest{4U, PinFunction::EncoderA, 1U, PeripheralKind::None, 2U},
                         PinClaimRequest{5U, PinFunction::EncoderB, 1U, PeripheralKind::None, 2U},
                         PinClaimRequest{6U, PinFunction::GpioOut}};
    std::array<ResolvedPin, 3> enc_res{};
    REQUIRE(checkInstance(kTestS3Board, {0U, enc}, strict, enc_res).ok());
    CHECK(enc_res[0].peripheral == PeripheralKind::Pcnt);
    CHECK(enc_res[1].unit == 2U);
    CHECK(enc_res[2].peripheral == PeripheralKind::Gpio);

    // A fixed-AF group without a unit: picked by default, refused when strict.
    const std::array i2c_any{PinClaimRequest{stm32Pin('B', 9), PinFunction::I2cSda, 1U},
                             PinClaimRequest{stm32Pin('B', 8), PinFunction::I2cScl, 1U}};
    CHECK(checkInstance(kTestH7Board, {0U, i2c_any}).ok());
    CHECK(checkInstance(kTestH7Board, {0U, i2c_any}, strict).conflict == ConflictKind::UnitRequired);
    const std::array i2c1{PinClaimRequest{stm32Pin('B', 9), PinFunction::I2cSda, 1U, PeripheralKind::None, 1U},
                          PinClaimRequest{stm32Pin('B', 8), PinFunction::I2cScl, 1U, PeripheralKind::None, 1U}};
    CHECK(checkInstance(kTestH7Board, {0U, i2c1}, strict).ok());
}

TEST_CASE("hwcaps checker: sub-units exist only on frequency-unit pools")
{
    // MCPWM units own their frequency.
    const std::array mcpwm_sub{PinClaimRequest{1U, PinFunction::MotorPwm, 0U, PeripheralKind::None, 0U, 0U, 25000U}};
    CHECK(checkInstance(kTestS3Board, {0U, mcpwm_sub}).conflict == ConflictKind::InvalidUnit);
    // The S3 has LEDC timers 0..3.
    const std::array bad_timer{PinClaimRequest{1U, PinFunction::ServoPwm, 0U, PeripheralKind::None, 0U, 4U, 50U}};
    CHECK(checkInstance(kTestS3Board, {0U, bad_timer}).conflict == ConflictKind::InvalidUnit);
    // STM32 timers have none.
    const std::array h7_sub{PinClaimRequest{stm32Pin('A', 8), PinFunction::ServoPwm, 0U, PeripheralKind::None, 1U, 0U,
                                            50U}};
    const CheckResult r = checkInstance(kTestH7Board, {0U, h7_sub});
    CHECK(r.conflict == ConflictKind::InvalidUnit);
    CHECK(r.unit == 0U);
}

TEST_CASE("hwcaps checker: a LayoutChecker reserves only what is committed (D-88)")
{
    CheckOptions opts;
    opts.require_explicit_units = true;
    opts.extra_reserved_pins.insert(17U);
    const std::array m0{PinClaimRequest{1U, PinFunction::MotorPwm, 0U, PeripheralKind::None, 0U, kNoUnit, 25000U}};
    const std::array m0_pin2{PinClaimRequest{2U, PinFunction::MotorPwm, 0U, PeripheralKind::None, 0U, kNoUnit, 25000U}};
    const std::array m1{PinClaimRequest{1U, PinFunction::MotorPwm, 0U, PeripheralKind::None, 1U, kNoUnit, 25000U}};
    const std::array on_link{PinClaimRequest{17U, PinFunction::GpioOut}};

    LayoutChecker checker;
    CHECK(checker.check({0U, m0}).conflict == ConflictKind::NoSuchPin); // no board yet
    checker.reset(kTestS3Board, opts);
    CHECK(checker.check({0U, on_link}).conflict == ConflictKind::PinReserved);

    // A check that is not committed reserves nothing.
    REQUIRE(checker.check({0U, m0}).ok());
    REQUIRE(checker.check({1U, m0_pin2}).ok());
    checker.commit();
    checker.commit(); // a second commit is a no-op

    const CheckResult busy = checker.check({2U, m0});
    CHECK(busy.conflict == ConflictKind::UnitBusy);
    CHECK(busy.conflict_with_instance == 1U);
    checker.commit(); // nothing pending after a failure
    REQUIRE(checker.check({3U, m1}).ok()); // pin 1 stayed free
    checker.commit();
    const CheckResult taken = checker.check({4U, m1});
    CHECK(taken.conflict == ConflictKind::PinConflict);
    CHECK(taken.conflict_with_instance == 3U);

    // reset() forgets every instance.
    checker.reset(kTestS3Board, opts);
    CHECK(checker.check({0U, m0_pin2}).ok());
}

namespace {

struct TestNeed {
    uint16_t param_id;
    PinFunction function;
    uint8_t group;
    uint16_t unit_param_id;
    uint16_t sub_unit_param_id;
};

uint32_t testValue(uint16_t id)
{
    switch (id) {
        case 1: return 5U;      // servo pin
        case 2: return 6U;      // encoder A
        case 3: return kNoPin;  // encoder B, unset
        case 4: return 7U;      // gpio
        case 9: return 3U;      // encoder unit
        case 14: return 2U;     // servo unit
        case 15: return 1U;     // LEDC timer
        case 20: return 50U;    // frequency
        default: return 0U;
    }
}

} // namespace

TEST_CASE("hwcaps checker: claimsFor builds claims from pin needs")
{
    const std::array<TestNeed, 4> needs{{
        {1U, PinFunction::ServoPwm, 0U, 14U, 15U},
        {2U, PinFunction::EncoderA, 1U, 9U, kNoParamId},
        {3U, PinFunction::EncoderB, 1U, 9U, kNoParamId},
        {4U, PinFunction::GpioOut, 0U, kNoParamId, kNoParamId},
    }};
    std::array<PinClaimRequest, kMaxPinsPerInstance> claims{};
    const size_t n = claimsFor(std::span<const TestNeed>(needs), 20U, testValue, claims);
    REQUIRE(n == 4U);
    CHECK(claims[0].pin == 5U);
    CHECK(claims[0].fn == PinFunction::ServoPwm);
    CHECK(claims[0].unit == 2U);
    CHECK(claims[0].sub_unit == 1U);
    CHECK(claims[0].frequency_hz == 50U);
    CHECK(claims[1].group == 1U);
    CHECK(claims[1].unit == 3U);
    CHECK(claims[1].sub_unit == kNoUnit);
    CHECK(claims[1].frequency_hz == 0U);
    CHECK(claims[2].pin == kNoPin);
    CHECK(claims[3].unit == kNoUnit);

    CheckOptions strict;
    strict.require_explicit_units = true;
    CHECK(checkInstance(kTestS3Board, {0U, std::span<const PinClaimRequest>(claims.data(), n)}, strict).ok());

    // No frequency param; an output span too small.
    CHECK(claimsFor(std::span<const TestNeed>(needs), kNoParamId, testValue, claims) == 4U);
    CHECK(claims[0].frequency_hz == 0U);
    std::array<PinClaimRequest, 3> small{};
    CHECK(claimsFor(std::span<const TestNeed>(needs), 20U, testValue, small) == 0U);
}

TEST_CASE("hwcaps checker: zero heap allocations on the checks and a LayoutChecker")
{
    const std::array i2c1{PinClaimRequest{stm32Pin('B', 9), PinFunction::I2cSda, 1U, PeripheralKind::I2c, 1U},
                          PinClaimRequest{stm32Pin('B', 8), PinFunction::I2cScl, 1U, PeripheralKind::I2c, 1U}};
    const std::array pwm1{PinClaimRequest{stm32Pin('A', 8), PinFunction::MotorPwm, 0U, PeripheralKind::Timer, 1U,
                                          kNoUnit, 25000U},
                          PinClaimRequest{stm32Pin('B', 0), PinFunction::GpioOut}};
    const std::array insts{InstanceRequest{0U, i2c1}, InstanceRequest{1U, pwm1}};
    std::array<CheckResult, 2> out{};
    std::array<ResolvedPin, 2> resolved{};
    static LayoutChecker checker;

    const uint64_t before = core_os::realtimeViolations();
    const bool prev = core_os::enterRealtime(true);
    const CheckResult single = checkInstance(kTestH7Board, insts[0], {}, resolved);
    const size_t failed = checkLayout(kTestH7Board, insts, out);
    const bool uart_ok = isValidUartLink(kTestS3Board, 43U, 44U);
    checker.reset(kTestH7Board);
    const CheckResult first = checker.check(insts[0], resolved);
    checker.commit();
    const CheckResult second = checker.check(insts[1]);
    core_os::leaveRealtime(prev);

    CHECK(core_os::realtimeViolations() == before);
    CHECK(single.ok());
    CHECK(failed == 0U);
    CHECK(uart_ok);
    CHECK(first.ok());
    CHECK(second.ok());
}
