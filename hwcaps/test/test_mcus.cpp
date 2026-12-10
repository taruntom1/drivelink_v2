#include "doctest.h"

#include <cstring>

#include "drivelink/hwcaps/registry.hpp"

using namespace drivelink::hwcaps;

TEST_CASE("hwcaps MCUs: ESP32-S3 table matches GPIO count and pools")
{
    const Mcu &s3 = kMcuEsp32s3;
    CHECK(s3.kind == McuKind::Esp32s3);
    CHECK(s3.cores == 2U);
    CHECK(s3.gpio_matrix);
    CHECK(s3.hash != 0U);
    CHECK(s3.pins.size() == 45U);
    for (uint8_t missing : {22U, 23U, 24U, 25U, 49U}) {
        CHECK(findPin(s3, missing) == nullptr);
    }
    REQUIRE(findPin(s3, 0U) != nullptr);
    CHECK(std::strcmp(findPin(s3, 0U)->name, "GPIO0") == 0);
    REQUIRE(findPin(s3, 48U) != nullptr);
    CHECK(std::strcmp(findPin(s3, 48U)->name, "GPIO48") == 0);

    REQUIRE(findPool(s3, PeripheralKind::Mcpwm) != nullptr);
    CHECK(findPool(s3, PeripheralKind::Mcpwm)->unit_count == 6U);
    REQUIRE(findPool(s3, PeripheralKind::Pcnt) != nullptr);
    CHECK(findPool(s3, PeripheralKind::Pcnt)->unit_count == 4U);
    REQUIRE(findPool(s3, PeripheralKind::Ledc) != nullptr);
    CHECK(findPool(s3, PeripheralKind::Ledc)->unit_count == 8U);
    CHECK(findPool(s3, PeripheralKind::Ledc)->freq_unit_count == 4U);
    REQUIRE(findPool(s3, PeripheralKind::I2c) != nullptr);
    CHECK(findPool(s3, PeripheralKind::I2c)->unit_count == 2U);
    REQUIRE(findPool(s3, PeripheralKind::Spi) != nullptr);
    CHECK(findPool(s3, PeripheralKind::Spi)->first_unit == 2U);
    CHECK(findPool(s3, PeripheralKind::Spi)->unit_count == 2U);
    REQUIRE(findPool(s3, PeripheralKind::Uart) != nullptr);
    CHECK(findPool(s3, PeripheralKind::Uart)->unit_count == 3U);
}

TEST_CASE("hwcaps MCUs: STM32H723VGT6 table matches LQFP100 pins and AFs")
{
    const Mcu &h7 = kMcuStm32h723vgtx;
    CHECK(h7.kind == McuKind::Stm32h723);
    CHECK(h7.cores == 1U);
    CHECK_FALSE(h7.gpio_matrix);
    CHECK(h7.hash != 0U);
    CHECK(h7.pins.size() == 82U);

    const PinDesc *pa8 = findPin(h7, stm32Pin('A', 8));
    REQUIRE(pa8 != nullptr);
    CHECK(std::strcmp(pa8->name, "PA8") == 0);
    const PinAltFunc *pa8_tim1 = findAltFunc(*pa8, PinFunction::MotorPwm, 1U, PeripheralKind::Timer);
    REQUIRE(pa8_tim1 != nullptr);
    CHECK(pa8_tim1->channel == 1U);
    CHECK(pa8_tim1->alt_func == 1U);
    CHECK(findAltFunc(*pa8, PinFunction::EncoderA, 1U, PeripheralKind::Timer) != nullptr);

    // TIM1_CH3 on PA10 serves PWM/servo, not encoder.
    const PinDesc *pa10 = findPin(h7, stm32Pin('A', 10));
    REQUIRE(pa10 != nullptr);
    CHECK(findAltFunc(*pa10, PinFunction::MotorPwm, 1U, PeripheralKind::Timer) != nullptr);
    CHECK(findAltFunc(*pa10, PinFunction::EncoderA, 1U, PeripheralKind::Timer) == nullptr);

    // TIM15 (PA2) and TIM12 (PB14) are PWM-only (not encoder timers).
    const PinDesc *pa2 = findPin(h7, stm32Pin('A', 2));
    REQUIRE(pa2 != nullptr);
    CHECK(findAltFunc(*pa2, PinFunction::MotorPwm, 15U, PeripheralKind::Timer) != nullptr);
    CHECK(findAltFunc(*pa2, PinFunction::EncoderA, 15U, PeripheralKind::Timer) == nullptr);

    // PC2_C / PC3_C normalized to PC2 / PC3 with SPI2 AF5.
    const PinDesc *pc2 = findPin(h7, stm32Pin('C', 2));
    REQUIRE(pc2 != nullptr);
    CHECK(std::strcmp(pc2->name, "PC2") == 0);
    CHECK(findAltFunc(*pc2, PinFunction::SpiMiso, 2U, PeripheralKind::Spi) != nullptr);

    // I2C1 on PB8/PB9 AF4; SPI1 on PB3/PB4/PD7 AF5.
    const PinDesc *pb8 = findPin(h7, stm32Pin('B', 8));
    const PinDesc *pb9 = findPin(h7, stm32Pin('B', 9));
    REQUIRE(pb8 != nullptr);
    REQUIRE(pb9 != nullptr);
    CHECK(findAltFunc(*pb8, PinFunction::I2cScl, 1U) != nullptr);
    CHECK(findAltFunc(*pb8, PinFunction::I2cScl, 1U)->alt_func == 4U);
    CHECK(findAltFunc(*pb9, PinFunction::I2cSda, 1U) != nullptr);
    CHECK(findAltFunc(*pb9, PinFunction::I2cSda, 1U)->alt_func == 4U);

    const PinDesc *pb3 = findPin(h7, stm32Pin('B', 3));
    const PinDesc *pb4 = findPin(h7, stm32Pin('B', 4));
    const PinDesc *pd7 = findPin(h7, stm32Pin('D', 7));
    REQUIRE(pb3 != nullptr);
    REQUIRE(pb4 != nullptr);
    REQUIRE(pd7 != nullptr);
    CHECK(findAltFunc(*pb3, PinFunction::SpiSclk, 1U)->alt_func == 5U);
    CHECK(findAltFunc(*pb4, PinFunction::SpiMiso, 1U)->alt_func == 5U);
    CHECK(findAltFunc(*pd7, PinFunction::SpiMosi, 1U)->alt_func == 5U);
}

TEST_CASE("hwcaps MCUs: STM32F411CEU6 table matches UFQFPN48 pins and AFs")
{
    const Mcu &f4 = kMcuStm32f411ceux;
    CHECK(f4.kind == McuKind::Stm32f411);
    CHECK_FALSE(f4.gpio_matrix);
    CHECK(f4.pins.size() == 36U);

    // TIM10 (PB8) is PWM-only; TIM4 (PB8) is CH3 so also not encoder.
    const PinDesc *pb8 = findPin(f4, stm32Pin('B', 8));
    REQUIRE(pb8 != nullptr);
    CHECK(findAltFunc(*pb8, PinFunction::MotorPwm, 10U) != nullptr);
    CHECK(findAltFunc(*pb8, PinFunction::EncoderA, 10U) == nullptr);
    CHECK(findAltFunc(*pb8, PinFunction::I2cScl, 1U)->alt_func == 4U);
}
