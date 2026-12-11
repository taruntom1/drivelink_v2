// The S3 aux target's pure parts: its board files (against aux_common's
// checks, the S3 devkit's hwcaps board and the generated aux devkit boards),
// the identity helpers and the exchange-start estimates of its slave drivers.

#include <algorithm>
#include <array>
#include <cstdint>

#include "doctest.h"

#include "aux_s3/control_timer.hpp"
#include "aux_s3/exchange_start.hpp"
#include "aux_s3/hal_math.hpp"
#include "aux_s3/identity.hpp"
#include "aux_test/fake_hal.hpp"
#include "aux_test/test_boards.hpp"
#include "boards/devkit.hpp"
#include "drivelink/aux_common/link_slave.hpp"
#include "drivelink/hwcaps/registry.hpp"

using namespace aux_test;
using aux_s3::S3Board;
namespace hw = drivelink::hwcaps;

TEST_CASE("S3 control one-shot follows the earliest deadline and retries failed programming")
{
    aux_s3::ControlTimer timer;
    uint32_t delay = 0;
    unsigned calls = 0;
    bool succeeds = true;
    const auto program = [&](uint32_t new_delay) {
        ++calls;
        delay = new_delay;
        return succeeds;
    };

    CHECK(timer.update(std::nullopt, 0, program));
    CHECK(calls == 0);
    CHECK(timer.update(10, 0xFFFFFFFCU, program));
    CHECK(delay == 14);
    CHECK(timer.update(10, 0, program));
    CHECK(calls == 1);
    CHECK(timer.update(12, 14, program));
    CHECK(delay == 1);

    succeeds = false;
    CHECK_FALSE(timer.update(100, 14, program));
    CHECK(delay == 86);
    succeeds = true;
    CHECK(timer.update(100, 15, program));
    CHECK(delay == 85);

    succeeds = false;
    CHECK_FALSE(timer.update(std::nullopt, 16, program));
    CHECK(delay == 0);
    succeeds = true;
    CHECK(timer.update(std::nullopt, 17, program));
    CHECK(calls == 6);
    CHECK(timer.update(std::nullopt, 18, program));
    CHECK(calls == 6);
}

namespace {

/// `s` against aux_common's checks, the S3 devkit's module pins and its
/// generated hwcaps board `hb` (hwcaps/defs/boards/, which replaces the board
/// file in M4b2): the same pin table, flags, transport, strap and enable pins.
void checkS3Board(const S3Board &s, const hw::Board &hb, hw::LinkTransport transport)
{
    CAPTURE(s.name);
    const Board &b = s.board;
    const hw::Board &main = hw::kBoardEsp32s3Devkit;
    CHECK(checkBoard(b) == BoardError::None);
    CHECK(hb.link_transport == transport);
    // Every pin the board names is a module pin of the S3 devkit, and the
    // hwcaps board's module pins are exactly the pin table.
    size_t module_pins = 0;
    for (const hw::PinDesc &p : hb.mcu->pins) {
        module_pins += hw::isModulePinAllowed(hb, p.code) ? 1U : 0U;
    }
    CHECK(module_pins == b.pins.size());
    for (const link::PinEntry &p : b.pins) {
        CAPTURE(p.code);
        CHECK(hw::isModulePinAllowed(main, p.code));
        CHECK(hw::isModulePinAllowed(hb, p.code));
        CHECK(p.code != 38); // RGB LED on some devkits
        CHECK(p.code != 48);
        const bool strapping = p.code == 0 || p.code == 3 || p.code == 45 || p.code == 46;
        CHECK(((p.flags & link::pin_flag::kUnsafeAtReset) != 0) == strapping);
        CHECK(((hw::pinFlags(hb, p.code) & hw::pin_flag::kUnsafeAtReset) != 0) == strapping);
    }
    for (uint8_t pin : b.transport_pins) {
        CAPTURE(pin);
        CHECK(hw::isModulePinAllowed(main, pin));
        CHECK((hw::pinFlags(hb, pin) & hw::pin_flag::kLinkOnly) != 0U);
    }
    for (uint8_t pin : b.strap_pins) {
        CHECK(hw::isModulePinAllowed(main, pin));
        CHECK((hw::pinFlags(hb, pin) & hw::pin_flag::kReserved) != 0U);
    }
    CHECK(hw::isModulePinAllowed(main, b.driver_enable_pin));
    CHECK((hw::pinFlags(hb, b.driver_enable_pin) & hw::pin_flag::kReserved) != 0U);
    for (uint8_t pin : aux_s3::devkit::kI2cStraps) {
        CHECK((hw::pinFlags(hb, pin) & hw::pin_flag::kReserved) != 0U);
    }
    // Neither bus's pins are offered, so one devkit can sit on both buses.
    for (uint8_t pin : {aux_s3::devkit::kSpiPins[0], aux_s3::devkit::kSpiPins[1], aux_s3::devkit::kSpiPins[2],
                        aux_s3::devkit::kSpiPins[3], aux_s3::devkit::kI2cPins[0], aux_s3::devkit::kI2cPins[1]}) {
        CHECK(findPin(b, pin) == nullptr);
    }
    // The pool sizes are those of the firmware HALs the target uses.
    REQUIRE(findPool(b, link::PeripheralKind::Mcpwm) != nullptr);
    CHECK(findPool(b, link::PeripheralKind::Mcpwm)->units == 6);
    REQUIRE(findPool(b, link::PeripheralKind::Ledc) != nullptr);
    CHECK(findPool(b, link::PeripheralKind::Ledc)->units == 8);
    CHECK(findPool(b, link::PeripheralKind::Ledc)->frequencies == 4);
    REQUIRE(findPool(b, link::PeripheralKind::Pcnt) != nullptr);
    CHECK(findPool(b, link::PeripheralKind::Pcnt)->units == 4);
}

} // namespace

TEST_CASE("s3 boards: both devkit boards pass the board checks and match their hwcaps boards")
{
    checkS3Board(aux_s3::devkit::devkitSpi(), hw::kBoardEsp32s3AuxDevkitSpi, hw::LinkTransport::SpiSlave);
    checkS3Board(aux_s3::devkit::devkitI2c(), hw::kBoardEsp32s3AuxDevkitI2c, hw::LinkTransport::I2cSlave);
}

TEST_CASE("s3 control scheduler: mixed rates stay on their deadlines across clock wrap")
{
    const S3Board s = aux_s3::devkit::devkitSpi();
    const auto req = request({closedLoop(1, 2, 6, 7, 1000), closedLoop(8, 9, 17, 18, 125)});
    Plan plan;
    REQUIRE(checkConfigure(s.board, req, plan).accepted());
    const std::array params{closedLoopParams(), closedLoopParams(1, 1)};
    FakeHal hal;
    ChannelBank bank(hal);
    constexpr TimeUs start = 0xFFFF'FF00U;
    bank.start(plan, start, params);
    CHECK(bank.nextControlDeadline(start) == start + 1000U);
    for (uint32_t step = 1; step <= 7; ++step) {
        CHECK(bank.nextControlDeadline(start + (step - 1U) * 1000U) == start + step * 1000U);
        bank.serviceControl(start + step * 1000U);
        CHECK(bank.controlTiming().ticks == step);
    }
    bank.serviceControl(start + 8350U);
    CHECK(bank.controlTiming().ticks == 9U);
    CHECK(bank.controlTiming().missed == 0U);
    CHECK(bank.controlTiming().max_lateness_us == 350U);
    CHECK(bank.nextControlDeadline(start + 8350U) == start + 9000U);

    // A late sample spans the real elapsed time. Neither channel replays
    // imaginary steps, and each next deadline stays on its own period.
    hal.counts = {4, 8};
    bank.serviceControl(start + 16500U);
    CHECK(bank.controlTiming().ticks == 11U);
    CHECK(bank.controlTiming().missed == 7U);
    CHECK(bank.nextControlDeadline(start + 16500U) == start + 17000U);
    link::CyclicState state;
    bank.readState(state);
    CHECK(state.channels[0].closed_loop.velocity == doctest::Approx(3.083772F));
    CHECK(state.channels[1].closed_loop.velocity == doctest::Approx(6.167544F));
}

TEST_CASE("s3 boards: transport pins match the slave driver pins")
{
    const S3Board spi = aux_s3::devkit::devkitSpi();
    CHECK(spi.board.transport == link::Transport::Spi);
    const std::array<uint8_t, 4> spi_pins{spi.spi.cs, spi.spi.mosi, spi.spi.sclk, spi.spi.miso};
    CHECK(std::equal(spi_pins.begin(), spi_pins.end(), spi.board.transport_pins.begin(),
                     spi.board.transport_pins.end()));
    CHECK(spi.spi.cs == 10); // SPI2's IOMUX pins
    CHECK(spi.spi.mosi == 11);
    CHECK(spi.spi.sclk == 12);
    CHECK(spi.spi.miso == 13);

    const S3Board i2c = aux_s3::devkit::devkitI2c();
    CHECK(i2c.board.transport == link::Transport::I2c);
    const std::array<uint8_t, 2> i2c_pins{i2c.i2c.sda, i2c.i2c.scl};
    CHECK(std::equal(i2c_pins.begin(), i2c_pins.end(), i2c.board.transport_pins.begin(),
                     i2c.board.transport_pins.end()));
    CHECK(i2c.i2c.port <= 1);
    CHECK(i2c.i2c.clock_hz == 400000);
}

TEST_CASE("s3 boards: node ids for every strap setting")
{
    const S3Board spi = aux_s3::devkit::devkitSpi();
    CHECK(nodeId(spi.board, 0) == 0);
    CHECK(nodeId(spi.board, 0xFF) == 0); // no straps

    const S3Board i2c = aux_s3::devkit::devkitI2c();
    CHECK(nodeId(i2c.board, 0b00) == 0x28);
    CHECK(nodeId(i2c.board, 0b01) == 0x29);
    CHECK(nodeId(i2c.board, 0b10) == 0x2A);
    CHECK(nodeId(i2c.board, 0b11) == 0x2B);

    FakeHal hal;
    hal.straps = 0b10;
    SlaveIdentity id;
    LinkSlave slave(i2c.board, id, hal);
    CHECK(slave.init(0) == BoardError::None);
    CHECK(slave.ready());
    CHECK(slave.nodeId() == 0x2A);
}

TEST_CASE("s3 boards: a full devkit configuration fits the pools")
{
    const S3Board s = aux_s3::devkit::devkitSpi();
    // Every MCPWM operator at two frequencies, two encoders on the unsafe
    // (strapping) pins, which take inputs, and two servos: 10 channels.
    const auto full = request({
        motor(1, 2, 25000), motor(6, 7, 25000), motor(8, 9, 20000), motor(17, 18, 20000), motor(21, 39, 25000),
        motor(40, 41, 25000), encoder(0, 3, 1000), encoder(45, 46, 1000), servo(42, 50), servo(47, 50),
    });
    Plan plan;
    const link::ConfigureResponse r = checkConfigure(s.board, full, plan);
    CHECK(r.accepted());
    // The S3 HAL opens each driver on the unit the plan resolved (D-68): the
    // MCPWM units 0..5, PCNT 0..3 and LEDC channels 0..7, each once, and a
    // servo's LEDC timer is its frequency slot.
    REQUIRE(plan.count == 10U);
    std::array<bool, 6> mcpwm{};
    std::array<bool, 4> pcnt{};
    std::array<bool, 8> ledc{};
    const auto take = [](auto &used, uint8_t unit) {
        REQUIRE(unit < used.size());
        CHECK_FALSE(used[unit]);
        used[unit] = true;
    };
    for (size_t i = 0; i < 6; ++i) {
        take(mcpwm, plan.channels[i].pins[0].unit);
    }
    for (size_t i = 6; i < 8; ++i) {
        take(pcnt, plan.channels[i].pins[0].unit);
        CHECK(plan.channels[i].pins[1].unit == plan.channels[i].pins[0].unit);
    }
    for (size_t i = 8; i < 10; ++i) {
        take(ledc, plan.channels[i].pins[0].unit);
        CHECK(plan.channels[i].pins[0].freq_slot < 4U);
    }
    CHECK(plan.channels[8].pins[0].freq_slot == plan.channels[9].pins[0].freq_slot); // both 50 Hz

    // Outputs on the unsafe pins are refused.
    const auto unsafe = request({motor(0, 3, 25000), servo(45, 50), motor(1, 46, 25000)});
    const link::ConfigureResponse u = checkConfigure(s.board, unsafe, plan);
    CHECK(u.results[0] == link::ConfigResult::UnsafePin);
    CHECK(u.results[1] == link::ConfigResult::UnsafePin);
    CHECK(u.results[2] == link::ConfigResult::UnsafePin); // DIR is an output too

    // The seventh motor finds no MCPWM operator.
    const auto motors = request({motor(1, 2), motor(6, 7), motor(8, 9), motor(17, 18), motor(21, 39),
                                 motor(40, 41), motor(42, 47)});
    const link::ConfigureResponse m = checkConfigure(s.board, motors, plan);
    CHECK(m.results[5] == link::ConfigResult::Ok);
    CHECK(m.results[6] == link::ConfigResult::PeripheralBusy);

    // Eight servos on four frequencies fit; a ninth finds no LEDC channel.
    const auto servos = request({servo(1, 50), servo(2, 50), servo(6, 100), servo(7, 100), servo(8, 200),
                                 servo(9, 200), servo(17, 300), servo(18, 300), servo(21, 50)});
    const link::ConfigureResponse sv = checkConfigure(s.board, servos, plan);
    CHECK(sv.results[7] == link::ConfigResult::Ok);
    CHECK(sv.results[8] == link::ConfigResult::PeripheralBusy);
    // A fifth frequency finds no LEDC timer.
    const auto freqs = request({servo(1, 50), servo(2, 100), servo(6, 200), servo(7, 300), servo(8, 333)});
    const link::ConfigureResponse fq = checkConfigure(s.board, freqs, plan);
    CHECK(fq.results[3] == link::ConfigResult::Ok);
    CHECK(fq.results[4] == link::ConfigResult::FrequencyConflict);

    const auto too_fast = request({motor(1, 2, 200000)});
    CHECK(checkConfigure(s.board, too_fast, plan).results[0] == link::ConfigResult::OutOfRange);
    const auto servo_fast = request({servo(1, 400)});
    CHECK(checkConfigure(s.board, servo_fast, plan).results[0] == link::ConfigResult::OutOfRange);
    const auto bus_pin = request({motor(10, 2, 25000)});
    CHECK(checkConfigure(s.board, bus_pin, plan).results[0] == link::ConfigResult::PinConflict);
    const auto other_bus_pin = request({motor(4, 2, 25000)});
    CHECK(checkConfigure(s.board, other_bus_pin, plan).results[0] == link::ConfigResult::NoSuchPin);

    // The fifth encoder finds no PCNT unit.
    const auto encoders = request({encoder(1, 2), encoder(6, 7), encoder(8, 9), encoder(17, 18), encoder(21, 39)});
    const link::ConfigureResponse e = checkConfigure(s.board, encoders, plan);
    CHECK(e.results[3] == link::ConfigResult::Ok);
    CHECK(e.results[4] == link::ConfigResult::PeripheralBusy);
}

TEST_CASE("s3 HAL: servo pulses in LEDC ticks and motor magnitudes as speeds")
{
    // 1500 µs at 50 Hz is 7.5 % of 16384 ticks.
    CHECK(aux_s3::servoDutyTicks(1500, 50) == 1229);
    CHECK(aux_s3::servoDutyTicks(1000, 50) == 819);
    CHECK(aux_s3::servoDutyTicks(2000, 333) == 10912);
    CHECK(aux_s3::servoDutyTicks(0, 50) == 0);
    CHECK(aux_s3::servoDutyTicks(20000, 50) == aux_s3::kServoMaxDutyTicks); // a whole period
    CHECK(aux_s3::servoDutyTicks(65535, 333) == aux_s3::kServoMaxDutyTicks);

    constexpr auto kFull = static_cast<uint16_t>(link::kDutyFullScale);
    CHECK(aux_s3::motorSpeed(0, false) == 0.0f);
    CHECK(aux_s3::motorSpeed(kFull, false) == 1.0f);
    CHECK(aux_s3::motorSpeed(kFull, true) == -1.0f);
    CHECK(aux_s3::motorSpeed(0xFFFF, true) == -1.0f); // clamped
    CHECK(aux_s3::motorSpeed(16384, false) == doctest::Approx(0.5).epsilon(0.001));
}

TEST_CASE("s3 identity: version strings")
{
    aux_s3::Version v;
    CHECK(aux_s3::parseVersion("0.2.1", v));
    CHECK(v.major == 0);
    CHECK(v.minor == 2);
    CHECK(v.patch == 1);
    CHECK(aux_s3::parseVersion("12.34.56+gabc1234.dirty", v));
    CHECK(v.major == 12);
    CHECK(v.minor == 34);
    CHECK(v.patch == 56);
    CHECK(aux_s3::parseVersion("1.0.0-rc1", v));

    const aux_s3::Version keep = v;
    const std::array<const char *, 9> bad_versions{"", "1", "1.2", "1.2.", "1..3", "a.b.c", "1.2.3x", "1.2.65536",
                                                   nullptr};
    for (const char *bad : bad_versions) {
        CAPTURE(bad == nullptr ? "(null)" : bad);
        CHECK_FALSE(aux_s3::parseVersion(bad, v));
        CHECK(v.major == keep.major);
        CHECK(v.patch == keep.patch);
    }
}

TEST_CASE("s3 identity: the session id changes every boot and is never 0")
{
    CHECK(aux_s3::nextSessionId(0, 0x00001234U) == 0x1234);
    CHECK(aux_s3::nextSessionId(0x1234, 0x56781234U) == 0x5678); // same as last boot: the high half
    CHECK(aux_s3::nextSessionId(0, 0x56780000U) == 0x5678);      // 0: the high half
    CHECK(aux_s3::nextSessionId(0x1234, 0x12341234U) == 0x1235); // both halves taken: step past
    CHECK(aux_s3::nextSessionId(0xFFFF, 0xFFFFFFFFU) == 1);      // wraps past 0
    CHECK(aux_s3::nextSessionId(0, 0) == 1);
    for (uint32_t r : {0U, 1U, 0xFFFFU, 0x10000U, 0xDEADBEEFU}) {
        for (uint16_t prev : {uint16_t{0}, uint16_t{1}, uint16_t{0xBEEF}, uint16_t{0xFFFF}}) {
            const uint16_t id = aux_s3::nextSessionId(prev, r);
            CHECK(id != 0);
            CHECK(id != prev);
        }
    }
}

TEST_CASE("s3 SPI: the exchange starts at the latest NSS edge at or before its end")
{
    std::array<int64_t, 4> ring{};
    int64_t out = -1;
    CHECK_FALSE(aux_s3::latestEdgeAtOrBefore(ring, 0, 100, out));

    // Pushes 0..5 at times 10, 20, ... 60: the ring keeps 30..60.
    for (uint32_t i = 0; i < 6; ++i) {
        ring[i % ring.size()] = static_cast<int64_t>(10 * (i + 1));
    }
    CHECK(aux_s3::latestEdgeAtOrBefore(ring, 6, 100, out));
    CHECK(out == 60);
    CHECK(aux_s3::latestEdgeAtOrBefore(ring, 6, 55, out));
    CHECK(out == 50);
    CHECK(aux_s3::latestEdgeAtOrBefore(ring, 6, 50, out)); // at the end itself
    CHECK(out == 50);
    CHECK(aux_s3::latestEdgeAtOrBefore(ring, 6, 30, out));
    CHECK(out == 30);
    out = -1;
    CHECK_FALSE(aux_s3::latestEdgeAtOrBefore(ring, 6, 25, out)); // 20 has left the ring
    CHECK(out == -1);
    // An edge with no transfer (the master clocked while no reply was
    // queued) is skipped by time, not by count.
    CHECK(aux_s3::latestEdgeAtOrBefore(ring, 6, 45, out));
    CHECK(out == 40);
}

TEST_CASE("s3 I2C: exchange start from the first request byte, with the fallback")
{
    // 29-byte request at 400 kHz: a byte time is 22.5 µs.
    CHECK(aux_s3::i2cByteTimesUs(1, 400000) == 22);
    CHECK(aux_s3::i2cByteTimesUs(2, 400000) == 45);
    CHECK(aux_s3::i2cByteTimesUs(29, 400000) == 652);
    CHECK(aux_s3::i2cByteTimesUs(31, 400000) == 697);

    aux_s3::I2cStartInput in;
    in.request_bytes = 29;
    in.clock_hz = 400000;
    in.first_byte_us = 10045; // START at 10000
    in.have_first_byte = true;
    in.match_us = 10045 + 652;
    aux_s3::I2cStart s = aux_s3::i2cExchangeStart(in);
    CHECK(s.from_first_byte);
    CHECK(s.start_us == 10000);

    // A slower real clock (6 %) still passes the check.
    in.match_us = 10045 + 691;
    CHECK(aux_s3::i2cExchangeStart(in).from_first_byte);
    // 25 % either way is the limit.
    in.match_us = 10045 + 489; // 652 * 0.75 = 489
    CHECK(aux_s3::i2cExchangeStart(in).from_first_byte);
    in.match_us = 10045 + 488;
    CHECK_FALSE(aux_s3::i2cExchangeStart(in).from_first_byte);
    in.match_us = 10045 + 815; // 652 * 1.25 = 815
    CHECK(aux_s3::i2cExchangeStart(in).from_first_byte);
    in.match_us = 10045 + 816;
    s = aux_s3::i2cExchangeStart(in);
    CHECK_FALSE(s.from_first_byte);
    CHECK(s.start_us == 10045 + 816 - 697); // the match minus 31 byte times

    // A stale first byte (from before a bus fault) falls back.
    in.first_byte_us = 2000;
    in.match_us = 10045 + 652;
    s = aux_s3::i2cExchangeStart(in);
    CHECK_FALSE(s.from_first_byte);
    CHECK(s.start_us == 10045 + 652 - 697);
    // A first byte after the match, or none at all, too.
    in.first_byte_us = 20000;
    CHECK_FALSE(aux_s3::i2cExchangeStart(in).from_first_byte);
    in.first_byte_us = 10045;
    in.have_first_byte = false;
    CHECK_FALSE(aux_s3::i2cExchangeStart(in).from_first_byte);
    // No clock or an empty request can't be judged.
    in.have_first_byte = true;
    in.clock_hz = 0;
    CHECK_FALSE(aux_s3::i2cExchangeStart(in).from_first_byte);
}
