#include "doctest.h"

#include <cstring>
#include <set>

#include "drivelink/hwcaps/checker.hpp"
#include "drivelink/hwcaps/registry.hpp"

using namespace drivelink::hwcaps;

namespace {

std::set<uint8_t> modulePins(const Board &board)
{
    std::set<uint8_t> out;
    for (const PinDesc &p : board.mcu->pins) {
        if (isModulePinAllowed(board, p.code)) {
            out.insert(p.code);
        }
    }
    return out;
}

std::set<uint8_t> linkPins(const Board &board)
{
    std::set<uint8_t> out;
    for (const PinDesc &p : board.mcu->pins) {
        if (isLinkPinAllowed(board, p.code)) {
            out.insert(p.code);
        }
    }
    return out;
}

std::set<uint8_t> range(uint8_t first, uint8_t last)
{
    std::set<uint8_t> out;
    for (unsigned c = first; c <= last; ++c) {
        out.insert(static_cast<uint8_t>(c));
    }
    return out;
}

} // namespace

TEST_CASE("hwcaps boards: every registry board has one table")
{
    CHECK(kAllBoards.size() == 4U);
    for (const Board *b : kAllBoards) {
        REQUIRE(b != nullptr);
        CHECK(findBoard(b->id) == b);
        CHECK(b->mcu != nullptr);
        CHECK(b->hash != 0U);
        CHECK(std::strlen(b->name) > 0U);
        for (size_t i = 1; i < b->overlays.size(); ++i) {
            CHECK(b->overlays[i - 1U].code < b->overlays[i].code);
        }
        for (const Board *other : kAllBoards) {
            if (other != b) {
                CHECK(other->hash != b->hash);
            }
        }
    }
    CHECK(findBoard(BoardId::Unknown) == nullptr);
}

TEST_CASE("hwcaps boards: the S3 devkit keeps the gpio_policy pin sets")
{
    // The sets core/gpio_policy.hpp held before M3b: GPIO 0-48 less 22-25,
    // reserved 19/20 (USB) and 26-37 (flash, PSRAM), UART0 43/44 link only.
    const Board &b = kBoardEsp32s3Devkit;
    CHECK(b.id == BoardId::Esp32s3Devkit);
    CHECK(b.mcu == &kMcuEsp32s3);
    CHECK(b.link_transport == LinkTransport::Uart);
    CHECK(b.link_tx_pin == 43U);
    CHECK(b.link_rx_pin == 44U);
    CHECK(isValidUartLink(b, 43U, 44U));

    std::set<uint8_t> link = range(0U, 48U);
    for (uint8_t c : {19U, 20U, 22U, 23U, 24U, 25U}) {
        link.erase(c);
    }
    for (uint8_t c = 26U; c <= 37U; ++c) {
        link.erase(c);
    }
    std::set<uint8_t> module = link;
    module.erase(43U);
    module.erase(44U);
    CHECK(linkPins(b) == link);
    CHECK(modulePins(b) == module);
    CHECK(module.size() == 29U);

    // Informational flags refuse nothing yet.
    CHECK((pinFlags(b, 0U) & pin_flag::kStrap) != 0U);
    CHECK(isModulePinAllowed(b, 0U));
    CHECK((pinFlags(b, 48U) & pin_flag::kBoardUsed) != 0U);
    CHECK(isModulePinAllowed(b, 48U));
    CHECK(std::strcmp(pinLabel(b, 19U), "USB_D-") == 0);
}

TEST_CASE("hwcaps boards: the S3 aux devkits keep both buses, straps and enable out")
{
    const std::set<uint8_t> expected{0U, 1U, 2U, 3U, 6U, 7U, 8U, 9U, 17U, 18U, 21U, 39U, 40U, 41U, 42U, 45U, 46U, 47U};
    CHECK(modulePins(kBoardEsp32s3AuxDevkitSpi) == expected);
    CHECK(modulePins(kBoardEsp32s3AuxDevkitI2c) == expected);
    CHECK(kBoardEsp32s3AuxDevkitSpi.link_transport == LinkTransport::SpiSlave);
    CHECK(kBoardEsp32s3AuxDevkitI2c.link_transport == LinkTransport::I2cSlave);
    for (uint8_t c : {10U, 11U, 12U, 13U}) {
        CHECK((pinFlags(kBoardEsp32s3AuxDevkitSpi, c) & pin_flag::kLinkOnly) != 0U);
        CHECK_FALSE(isLinkPinAllowed(kBoardEsp32s3AuxDevkitI2c, c));
    }
    for (uint8_t c : {4U, 5U}) {
        CHECK((pinFlags(kBoardEsp32s3AuxDevkitI2c, c) & pin_flag::kLinkOnly) != 0U);
        CHECK_FALSE(isLinkPinAllowed(kBoardEsp32s3AuxDevkitSpi, c));
    }
    for (uint8_t c : {0U, 3U, 45U, 46U}) {
        CHECK((pinFlags(kBoardEsp32s3AuxDevkitSpi, c) & pin_flag::kUnsafeAtReset) != 0U);
    }
}

TEST_CASE("hwcaps boards: WeAct MiniSTM32H723 overlay")
{
    const Board &b = kBoardWeactMiniStm32h723;
    CHECK(b.mcu == &kMcuStm32h723vgtx);
    CHECK(b.link_transport == LinkTransport::UsbCdc);
    CHECK(b.link_tx_pin == kNoPin);
    CHECK(b.led_pin == stm32Pin('E', 3));
    CHECK(b.led_active_high);
    REQUIRE(b.external_flash.size() == 2U);
    CHECK(b.external_flash[0].bus == PeripheralKind::Octospi);
    CHECK(b.external_flash[0].size_kb == 8192U);
    CHECK(b.external_flash[1].bus == PeripheralKind::Spi);
    CHECK(b.external_flash[1].unit == 1U);

    const std::pair<char, uint8_t> reserved[] = {
        {'H', 0}, {'H', 1}, {'C', 14}, {'C', 15}, {'A', 13}, {'A', 14}, {'A', 11}, {'A', 12},
        {'B', 3}, {'B', 4}, {'D', 6}, {'D', 7}, {'B', 2}, {'B', 6}, {'D', 11}, {'D', 12},
        {'D', 13}, {'E', 2}, {'E', 3}, {'C', 13},
    };
    for (const auto &[port, pin] : reserved) {
        CAPTURE(port);
        CAPTURE(pin);
        CHECK_FALSE(isLinkPinAllowed(b, stm32Pin(port, pin)));
    }
    CHECK(modulePins(b).size() == 82U - 20U);

    CHECK((pinFlags(b, stm32Pin('A', 15)) & pin_flag::kUnsafeAtReset) != 0U);
    CHECK(isModulePinAllowed(b, stm32Pin('A', 15)));
    for (uint8_t pin = 10U; pin <= 14U; ++pin) {
        CHECK((pinFlags(b, stm32Pin('E', pin)) & pin_flag::kBoardUsed) != 0U);
        CHECK(isModulePinAllowed(b, stm32Pin('E', pin)));
    }
    CHECK(std::strcmp(pinLabel(b, stm32Pin('B', 9)), "CAM_SDA") == 0);
}

TEST_CASE("hwcaps boards: main boards carry their default layout (D-89)")
{
    // Loop params by protocol item id: rate_hz 1, realtime 2, core 3, priority 4.
    const auto param = [](const DefaultInstance &e, uint16_t id) -> uint32_t {
        for (const DefaultParam &p : e.params) {
            if (p.id == id) {
                return p.value;
            }
        }
        FAIL("param " << id << " missing");
        return 0;
    };
    for (const Board *b : {&kBoardEsp32s3Devkit, &kBoardWeactMiniStm32h723}) {
        CAPTURE(b->name);
        REQUIRE(b->default_layout.size() == 2U);
        const DefaultInstance &control = b->default_layout[0];
        const DefaultInstance &sensor = b->default_layout[1];
        CHECK(control.instance == 0U);
        CHECK(control.loop == kNoLoop);
        CHECK(std::strcmp(control.label, "control") == 0);
        CHECK(param(control, 1) == 1000U);
        CHECK(param(control, 2) == 1U);
        CHECK(param(control, 3) == (b->mcu->cores > 1U ? 1U : 0U));
        CHECK(param(control, 4) == 20U);
        CHECK(sensor.instance == 1U);
        CHECK(std::strcmp(sensor.label, "sensor") == 0);
        CHECK(param(sensor, 2) == 0U);
        CHECK(param(sensor, 3) == 0U);
    }
    CHECK(kBoardEsp32s3AuxDevkitSpi.default_layout.empty());
    CHECK(kBoardEsp32s3AuxDevkitI2c.default_layout.empty());
}
