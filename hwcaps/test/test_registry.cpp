#include "doctest.h"

#include <cstring>

#include "drivelink/hwcaps/registry.hpp"

using namespace drivelink::hwcaps;

TEST_CASE("hwcaps registry: permanent wire values and lookup helpers")
{
    CHECK(static_cast<uint8_t>(McuKind::Unknown) == 0U);
    CHECK(static_cast<uint8_t>(McuKind::Esp32s3) == 1U);
    CHECK(static_cast<uint8_t>(McuKind::Stm32f411) == 2U);
    CHECK(static_cast<uint8_t>(McuKind::Stm32h723) == 3U);

    CHECK(static_cast<uint16_t>(BoardId::Unknown) == 0U);
    CHECK(static_cast<uint16_t>(BoardId::Esp32s3Devkit) == 1U);
    CHECK(static_cast<uint16_t>(BoardId::Esp32s3AuxDevkitSpi) == 2U);
    CHECK(static_cast<uint16_t>(BoardId::Esp32s3AuxDevkitI2c) == 3U);
    CHECK(static_cast<uint16_t>(BoardId::WeactMiniStm32h723) == 4U);

    CHECK(isKnown(McuKind::Stm32h723));
    CHECK_FALSE(isKnown(static_cast<McuKind>(250)));
    CHECK(std::strcmp(nameOf(McuKind::Stm32h723), "stm32h723") == 0);
    CHECK(std::strcmp(nameOf(BoardId::WeactMiniStm32h723), "weact_mini_stm32h723") == 0);
    CHECK(std::strcmp(nameOf(LinkTransport::UsbCdc), "usb_cdc") == 0);
    CHECK(kRegistryHash != 0U);

    REQUIRE(findMcu(McuKind::Esp32s3) == &kMcuEsp32s3);
    REQUIRE(findMcu(McuKind::Stm32f411) == &kMcuStm32f411ceux);
    REQUIRE(findMcu(McuKind::Stm32h723) == &kMcuStm32h723vgtx);
    CHECK(findMcu(McuKind::Unknown) == nullptr);

    CHECK(findMcuByPart("ESP32-S3") == &kMcuEsp32s3);
    CHECK(findMcuByPart("STM32H723VGT6") == &kMcuStm32h723vgtx);
    CHECK(findMcuByPart("STM32F411CEU6") == &kMcuStm32f411ceux);
    CHECK(findMcuByPart("NOPE") == nullptr);
}
