#include "doctest.h"

#include <array>

#include "core_os/realtime.hpp"
#include "drivelink/hwcaps/checker.hpp"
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
    const std::array extra{uint8_t{17U}, uint8_t{18U}};
    CheckOptions opts;
    opts.extra_reserved_pins = extra;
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
constexpr std::array<PeripheralPool, 1> kWidePools{{{PeripheralKind::I2c, 0U, 100U, 0U, 0U, true}}};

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

TEST_CASE("hwcaps checker: zero heap allocations on checkInstance, checkLayout, and isValidUartLink")
{
    const std::array i2c1{PinClaimRequest{stm32Pin('B', 9), PinFunction::I2cSda, 1U, PeripheralKind::I2c, 1U},
                          PinClaimRequest{stm32Pin('B', 8), PinFunction::I2cScl, 1U, PeripheralKind::I2c, 1U}};
    const std::array pwm1{PinClaimRequest{stm32Pin('A', 8), PinFunction::MotorPwm, 0U, PeripheralKind::Timer, 1U,
                                          kNoUnit, 25000U},
                          PinClaimRequest{stm32Pin('B', 0), PinFunction::GpioOut}};
    const std::array insts{InstanceRequest{0U, i2c1}, InstanceRequest{1U, pwm1}};
    std::array<CheckResult, 2> out{};
    std::array<ResolvedPin, 2> resolved{};

    const uint64_t before = core_os::realtimeViolations();
    const bool prev = core_os::enterRealtime(true);
    const CheckResult single = checkInstance(kTestH7Board, insts[0], {}, resolved);
    const size_t failed = checkLayout(kTestH7Board, insts, out);
    const bool uart_ok = isValidUartLink(kTestS3Board, 43U, 44U);
    core_os::leaveRealtime(prev);

    CHECK(core_os::realtimeViolations() == before);
    CHECK(single.ok());
    CHECK(failed == 0U);
    CHECK(uart_ok);
}
