// The DriveLink half of the aux link conformance suite (aux controller design
// §10, §13): DriveLink's AuxLinkEngine against the aux's own common code
// (aux_common's LinkSlave) end to end, over FakeBus with SPI and I2C framing.
// The aux half is aux_controller/test/native/tests/test_conformance.cpp.

#include "doctest.h"

#include <array>
#include <vector>

#include "aux_link_rig.hpp"

using namespace aux_link_test;

namespace {

constexpr std::array kTransports{link::Transport::Spi, link::Transport::I2c};

/// A board with the most pins HELLO can carry (48): the largest HELLO
/// (about 949 bytes, 46 fragments).
struct LargeBoard {
    explicit LargeBoard(link::Transport transport)
    {
        for (size_t i = 0; i < pins.size(); ++i) {
            pins[i] = aux_test::espPin(static_cast<uint8_t>(i + 1U),
                                       i == pins.size() - 1U ? link::pin_flag::kUnsafeAtReset : uint8_t{0});
        }
        board.transport = transport;
        board.node_id_base = transport == link::Transport::Spi ? uint8_t{1} : uint8_t{0x28};
        if (transport == link::Transport::Spi) {
            board.transport_pins = spi_pins;
        } else {
            board.transport_pins = i2c_pins;
        }
        board.driver_enable_pin = 56;
        board.pins = pins;
        board.pools = pools;
        board.max_channels = 16;
        board.limits = {1000, 40000, 40, 400, 1000};
    }

    std::array<link::PinEntry, link::kMaxPins> pins{};
    std::array<uint8_t, 4> spi_pins{50, 51, 52, 53};
    std::array<uint8_t, 2> i2c_pins{50, 51};
    std::array<ac::PeripheralPool, 3> pools{
        ac::PeripheralPool{link::PeripheralKind::Mcpwm, 6, 0},
        ac::PeripheralPool{link::PeripheralKind::Ledc, 8, 4},
        ac::PeripheralPool{link::PeripheralKind::Pcnt, 4, 0},
    };
    ac::Board board;
};

std::vector<link::ChannelConfig> espChannels()
{
    return {aux_test::motor(1, 2), aux_test::encoder(3, 4), aux_test::servo(5)};
}

} // namespace

TEST_CASE("aux conformance (DriveLink): closed-loop gains, telemetry, force and recovery")
{
    for (const link::Transport transport : kTransports) {
        CAPTURE(static_cast<int>(transport));
        const auto config = transport == link::Transport::Spi
                                ? aux_test::closedLoop(0x08, 0x10, 0x00, 0x01, 1000, link::Telemetry::Full)
                                : aux_test::closedLoop(1, 2, 3, 4, 500, link::Telemetry::Basic);
        Rig rig(boardFor(transport), {config});
        REQUIRE(rig.tickUntil([&] { return rig.engine.state() == LinkState::Configuring; }));
        for (int i = 0; i < 20; ++i) {
            rig.tick();
        }
        CHECK(rig.slave->activeEpoch() == 0U);
        CHECK(rig.hal.take().empty());
        auto params = aux_test::closedLoopParams();
        REQUIRE(rig.engine.setClosedLoopParams(0, params));
        REQUIRE(rig.toCyclic());
        CHECK_FALSE(rig.engine.closedLoopParamsPending(0));
        CHECK(rig.hal.take() == std::vector<std::string>{"motorOpen 0", "encoderOpen 0"});
        CHECK(rig.engine.reading(0).closed_loop.waiting_for_command);

        rig.engine.setArmed(true);
        rig.engine.setForced(0, false);
        rig.engine.setClosedLoopCommand(0, {link::ControlMode::Velocity, 1.0F, 1});
        REQUIRE(rig.tickUntil([&] { return rig.engine.reading(0).closed_loop.duty == 0.5F; }));
        CHECK(rig.hal.enable);
        CHECK(rig.engine.reading(0).closed_loop.vel.p_term ==
              (config.telemetry == link::Telemetry::Full ? 0.5F : 0.0F));

        params.vel.kp = 0.25F;
        REQUIRE(rig.engine.setClosedLoopParams(0, params));
        REQUIRE(rig.engine.closedLoopParamsPending(0));
        rig.tick(); // The first update becomes the in-flight snapshot.
        params.vel.kp = 0.125F;
        REQUIRE(rig.engine.setClosedLoopParams(0, params));
        REQUIRE(rig.tickUntil([&] { return !rig.engine.closedLoopParamsPending(0); }));
        REQUIRE(rig.tickUntil([&] { return rig.engine.reading(0).closed_loop.duty == 0.125F; }));

        REQUIRE(rig.engine.requestResetIntegrators(0));
        CHECK_FALSE(rig.engine.requestResetIntegrators(0));
        REQUIRE(rig.tickUntil([&] { return !rig.engine.resetIntegratorsPending(0); }));
        CHECK(rig.engine.state() == LinkState::Cyclic);

        rig.engine.setForced(0, true);
        REQUIRE(rig.tickUntil([&] { return !rig.hal.enable; }));
        rig.engine.setForced(0, false);
        for (int i = 0; i < 8; ++i) {
            rig.tick();
        }
        CHECK_FALSE(rig.hal.enable);
        rig.engine.setClosedLoopCommand(0, {link::ControlMode::Velocity, 1.0F, 2});
        REQUIRE(rig.tickUntil([&] { return rig.hal.enable; }));

        rig.engine.setArmed(false);
        REQUIRE(rig.tickUntil([&] { return !rig.hal.enable; }));
        const uint16_t first_epoch = rig.engine.epoch();
        rig.engine.setTiming(kPeriodUs, static_cast<uint16_t>(rig.engine.effectiveTimeoutMs() + 10U));
        REQUIRE(rig.tickUntil([&] {
            return rig.engine.epoch() != first_epoch && rig.engine.state() == LinkState::Cyclic;
        }));
        CHECK_FALSE(rig.engine.closedLoopParamsPending(0));

        rig.bootAux(identity(0x1002));
        REQUIRE(rig.tickUntil([&] { return rig.engine.resetCount() == 1U; }));
        CHECK(rig.engine.closedLoopParamsPending(0));
        REQUIRE(rig.toCyclic());
        CHECK_FALSE(rig.engine.closedLoopParamsPending(0));
        CHECK_FALSE(rig.hal.enable);
        rig.engine.setArmed(true);
        rig.engine.setClosedLoopCommand(0, {link::ControlMode::Velocity, 1.0F, 3});
        REQUIRE(rig.tickUntil([&] { return rig.engine.reading(0).closed_loop.duty == 0.125F; }));
    }
}

TEST_CASE("aux conformance (DriveLink): change the closed-loop geometry while disarmed")
{
    for (const link::Transport transport : kTransports) {
        CAPTURE(static_cast<int>(transport));
        const auto config = transport == link::Transport::Spi
            ? aux_test::closedLoop(0x08, 0x10, 0x00, 0x01, 500, link::Telemetry::Basic)
            : aux_test::closedLoop(1, 2, 3, 4, 500, link::Telemetry::Basic);
        Rig rig(boardFor(transport), {config});
        REQUIRE(rig.engine.setClosedLoopParams(0, aux_test::closedLoopParams()));
        REQUIRE(rig.toCyclic());
        const auto first_epoch = rig.slave->activeEpoch();
        rig.engine.setArmed(true);
        CHECK_FALSE(rig.engine.setClosedLoopConfig(0, 1000, link::Telemetry::Full));
        rig.engine.setArmed(false);
        REQUIRE(rig.engine.setClosedLoopConfig(0, 1000, link::Telemetry::Full));
        CHECK(rig.engine.closedLoopParamsPending(0));
        REQUIRE(rig.toCyclic());
        CHECK(rig.slave->activeEpoch() != first_epoch);
        CHECK_FALSE(rig.engine.closedLoopParamsPending(0));
        CHECK_FALSE(rig.hal.enable);

        rig.engine.setArmed(true);
        rig.engine.setForced(0, false);
        rig.engine.setClosedLoopCommand(0, {link::ControlMode::Velocity, 1.F, 1});
        REQUIRE(rig.tickUntil([&] { return rig.engine.reading(0).closed_loop.vel.p_term == .5F; }));
    }
}

TEST_CASE("aux conformance (DriveLink): a lost setpoint cannot cross an arm or mode boundary")
{
    for (const link::Transport transport : kTransports) {
        CAPTURE(static_cast<int>(transport));
        const auto config = transport == link::Transport::Spi
                                ? aux_test::closedLoop(0x08, 0x10, 0x00, 0x01)
                                : aux_test::closedLoop(1, 2, 3, 4);
        Rig rig(boardFor(transport), {config});
        REQUIRE(rig.engine.setClosedLoopParams(0, aux_test::closedLoopParams()));
        REQUIRE(rig.toCyclic());
        rig.engine.setArmed(true);
        rig.engine.setForced(0, false);
        rig.engine.setClosedLoopCommand(0, {link::ControlMode::OpenLoop, 0.25F, 1});
        REQUIRE(rig.tickUntil([&] { return rig.engine.reading(0).closed_loop.duty == 0.25F; }));

        rig.engine.setClosedLoopCommand(0, {link::ControlMode::OpenLoop, 0.75F, 2});
        rig.bus.injectNext({aux_test::BusFault::Kind::DropRequest});
        rig.tick();
        rig.engine.setArmed(false);
        rig.engine.setArmed(true);
        rig.bus.injectNext({aux_test::BusFault::Kind::DropRequest}); // Lose the first forced boundary too.
        for (int i = 0; i < 12; ++i) {
            rig.tick();
        }
        CHECK_FALSE(rig.hal.enable);
        CHECK(rig.engine.reading(0).closed_loop.waiting_for_command);
        rig.engine.setClosedLoopCommand(0, {link::ControlMode::OpenLoop, 0.5F, 3});
        REQUIRE(rig.tickUntil([&] { return rig.engine.reading(0).closed_loop.duty == 0.5F; }));

        rig.engine.setClosedLoopCommand(0, {link::ControlMode::OpenLoop, 0.75F, 4});
        rig.bus.injectNext({aux_test::BusFault::Kind::DropRequest});
        rig.tick();
        rig.engine.setClosedLoopCommand(0, {link::ControlMode::Velocity, 1.5F, 4});
        rig.bus.injectNext({aux_test::BusFault::Kind::DropRequest});
        for (int i = 0; i < 12; ++i) {
            rig.tick();
        }
        CHECK(rig.engine.reading(0).closed_loop.waiting_for_command);
        CHECK(rig.engine.reading(0).closed_loop.duty == 0.5F);
        rig.engine.setClosedLoopCommand(0, {link::ControlMode::Velocity, 1.5F, 5});
        REQUIRE(rig.tickUntil([&] { return !rig.engine.reading(0).closed_loop.waiting_for_command; }));
        CHECK(rig.engine.reading(0).closed_loop.velocity_target == 1.5F);
    }
}

TEST_CASE("aux conformance (DriveLink): a boundary waits for its valid reply")
{
    for (const auto transport : kTransports) {
        for (const auto fault : {aux_test::BusFault::Kind::DropReply, aux_test::BusFault::Kind::CorruptReplyByte}) {
            CAPTURE(static_cast<int>(transport));
            CAPTURE(static_cast<int>(fault));
            const auto config = transport == link::Transport::Spi
                                    ? aux_test::closedLoop(0x08, 0x10, 0x00, 0x01)
                                    : aux_test::closedLoop(1, 2, 3, 4);
            Rig rig(boardFor(transport), {config});
            link::Layout layout;
            REQUIRE(layout.add(config.cls, config.telemetry));
            link::CyclicCommand tx;
            REQUIRE(rig.engine.setClosedLoopParams(0, aux_test::closedLoopParams()));
            REQUIRE(rig.toCyclic());
            rig.engine.setArmed(true);
            rig.engine.setForced(0, false);
            rig.tick(); // Send the forced arm boundary.
            rig.engine.setClosedLoopCommand(0, {link::ControlMode::OpenLoop, .25F, 1});
            rig.bus.injectNext({fault, 5}); // The reply prepared for the boundary.
            rig.tick();
            rig.tick(); // Poll the invalid echo and send the boundary again.
            REQUIRE(rig.adapter.lastCommand(tx, layout, rig.node));
            CHECK((tx.force_mask & 1U) != 0U);
            CHECK_FALSE(rig.hal.enable);
            REQUIRE(rig.tickUntil([&] { return rig.engine.reading(0).closed_loop.duty == .25F; }));

            rig.engine.setClosedLoopCommand(0, {link::ControlMode::Velocity, 1.F, 1});
            rig.tick();
            rig.engine.setClosedLoopCommand(0, {link::ControlMode::Velocity, 2.F, 2});
            rig.bus.injectNext({fault, 5});
            rig.tick();
            rig.tick();
            REQUIRE(rig.adapter.lastCommand(tx, layout, rig.node));
            CHECK(tx.channels[0].closed_loop.mode == link::ControlMode::Velocity);
            CHECK(tx.channels[0].closed_loop.counter == 1U);
            REQUIRE(rig.tickUntil([&] { return rig.engine.reading(0).closed_loop.velocity_target == 2.F; }));
            CHECK(rig.engine.state() == LinkState::Cyclic);
        }
    }
}

TEST_CASE("aux conformance (DriveLink): live control acknowledgements at 2 kHz / 125 Hz")
{
    for (const auto transport : kTransports) {
        CAPTURE(static_cast<int>(transport));
        const auto config = transport == link::Transport::Spi
                                ? aux_test::closedLoop(0x08, 0x10, 0x00, 0x01, 125)
                                : aux_test::closedLoop(1, 2, 3, 4, 125);
        Rig rig(boardFor(transport), {config}, 0xFF, 500);
        auto params = aux_test::closedLoopParams();
        REQUIRE(rig.engine.setClosedLoopParams(0, params));
        REQUIRE(rig.toCyclic());
        rig.engine.setArmed(true);
        rig.engine.setForced(0, false);
        rig.engine.setClosedLoopCommand(0, {link::ControlMode::OpenLoop, .25F, 1});
        REQUIRE(rig.tickUntil([&] { return rig.hal.enable; }));
        const auto epoch = rig.engine.epoch();
        for (int phase = 0; phase < 16; ++phase) {
            CAPTURE(phase);
            const auto waitForPhase = [&] {
                return rig.tickUntil([&] { return (rig.now() / 500) % 16 == phase; });
            };
            REQUIRE(waitForPhase());
            params.vel.kp += .01F;
            REQUIRE(rig.engine.setClosedLoopParams(0, params));
            REQUIRE(rig.tickUntil([&] { return !rig.engine.closedLoopParamsPending(0); }));
            REQUIRE(waitForPhase());
            REQUIRE(rig.engine.requestResetIntegrators(0));
            REQUIRE(rig.tickUntil([&] { return !rig.engine.resetIntegratorsPending(0); }));
            CHECK(rig.engine.counters().request_retries == 0U);
        }

        link::Layout layout;
        REQUIRE(layout.add(config.cls, config.telemetry));
        const auto geometry = link::transferGeometry(transport, layout);
        rig.adapter.rewrite_reply = [&](auto &rx) {
            if (rx.size() >= geometry.txBytes(true)) {
                auto *data = rx.data() + geometry.tx_mailbox_offset;
                link::FrameHeader header;
                link::Fragment fragment;
                if (link::decodeMailbox(data, link::kMailboxFrameBytes, link::Kind::MailboxReply, rig.node, header,
                                        fragment) == link::FrameError::None && fragment.fseq != 0U) {
                    data[0] ^= 1U; // Lose the response while letting the request's fragments be acknowledged.
                }
            }
        };
        REQUIRE(rig.engine.requestResetIntegrators(0));
        REQUIRE(rig.tickUntil([&] { return rig.engine.counters().request_retries == 1U; }));
        CHECK(rig.engine.resetIntegratorsPending(0));
        rig.adapter.rewrite_reply = {};
        REQUIRE(rig.tickUntil([&] { return !rig.engine.resetIntegratorsPending(0); }));
        CHECK(rig.engine.epoch() == epoch);
        CHECK(rig.engine.state() == LinkState::Cyclic);
        CHECK(rig.hal.enable);
    }
}

TEST_CASE("aux conformance (DriveLink): the largest HELLO in fragments")
{
    for (const link::Transport transport : kTransports) {
        CAPTURE(static_cast<int>(transport));
        LargeBoard large(transport);
        Rig rig(large.board, espChannels());
        REQUIRE(rig.toCyclic(800));
        CHECK(rig.engine.hello().pin_count == link::kMaxPins);
        CHECK(rig.engine.hello().transport == transport);
        CHECK(rig.engine.counters().request_retries == 0U);
        const link::Counters aux = rig.slave->counters();
        CHECK(aux.mailbox_duplicates == 0U);
        CHECK(aux.mailbox_errors == 0U);
        CHECK(aux.cyclic_crc_errors == 0U);
        CHECK(rig.slave->stats().unexpected_packed == 0U);
    }
}

TEST_CASE("aux conformance (DriveLink): SPI padding and packed mailbox frames")
{
    for (const link::Transport transport : kTransports) {
        CAPTURE(static_cast<int>(transport));
        Rig rig(transport);
        REQUIRE(rig.toCyclic());
        for (int i = 0; i < 10; ++i) {
            rig.tick();
        }
        const link::TransferGeometry empty = link::transferGeometry(transport, link::Layout{});
        const link::TransferGeometry full = link::transferGeometry(transport, layoutFor(transport));
        size_t packed = 0;
        for (const std::vector<uint8_t> &tx : rig.adapter.txs) {
            const size_t n = tx.size();
            const bool known = n == empty.rxBytes(false) || n == empty.rxBytes(true) || n == full.rxBytes(false) ||
                               n == full.rxBytes(true);
            CHECK(known);
            if (n == empty.rxBytes(true) || n == full.rxBytes(true)) {
                ++packed;
            }
            if (transport == link::Transport::Spi) {
                CHECK(n % 4U == 0U);
            }
        }
        CHECK(packed > 0U); // HELLO, CONFIGURE and START went packed
        if (transport == link::Transport::Spi) {
            CHECK(empty.rxBytes(false) == 16U); // the 13-byte empty frame padded to L
        } else {
            CHECK(empty.rxBytes(true) == 13U + link::kMailboxFrameBytes); // no padding
        }
        CHECK(rig.slave->stats().unexpected_packed == 0U);
        CHECK(rig.slave->counters().mailbox_errors == 0U);
        CHECK(rig.engine.counters().header_errors == 0U);
    }
}

TEST_CASE("aux conformance (DriveLink): reconfiguration and the START switch")
{
    for (const link::Transport transport : kTransports) {
        CAPTURE(static_cast<int>(transport));
        Rig rig(transport);
        REQUIRE(rig.toCyclic());
        const uint16_t first = rig.engine.epoch();
        const uint32_t lost = rig.engine.counters().lost_cycles;
        rig.engine.setTiming(kPeriodUs, static_cast<uint16_t>(rig.engine.effectiveTimeoutMs() + 10U));
        rig.tick();
        REQUIRE(rig.toCyclic());
        CHECK(rig.engine.epoch() != first);
        CHECK(rig.slave->activeEpoch() == rig.engine.epoch());
        CHECK(rig.slave->wireEpoch() == rig.engine.epoch());
        // The old layout ran until the switch, the switch reply was ignored:
        // no cycle was lost.
        CHECK(rig.engine.counters().lost_cycles == lost);
        CHECK(rig.slave->counters().cyclic_epoch_mismatches == 0U);
    }
}

TEST_CASE("aux conformance (DriveLink): lost and corrupt exchanges")
{
    for (const link::Transport transport : kTransports) {
        CAPTURE(static_cast<int>(transport));
        Rig rig(transport);
        REQUIRE(rig.toCyclic());
        const EngineCounters before = rig.engine.counters();
        rig.bus.injectNext({aux_test::BusFault::Kind::CorruptReplyByte, 5});
        rig.tick();
        rig.tick();
        CHECK(rig.engine.counters().crc_errors == before.crc_errors + 1U);
        rig.bus.injectNext({aux_test::BusFault::Kind::CorruptRequestByte, 5});
        for (int i = 0; i < 3; ++i) {
            rig.tick();
        }
        CHECK(rig.engine.counters().seq_errors == before.seq_errors + 1U);
        CHECK(rig.slave->counters().cyclic_crc_errors == 1U);
        rig.bus.injectNext({aux_test::BusFault::Kind::DropBoth});
        for (int i = 0; i < 5; ++i) {
            rig.tick();
        }
        CHECK(rig.engine.state() == LinkState::Cyclic);
        CHECK(rig.engine.counters().lost_cycles >= before.lost_cycles + 3U);
        CHECK(rig.engine.counters().lost_cycles <= before.lost_cycles + 5U);
    }
}

TEST_CASE("aux conformance (DriveLink): an I2C partial read is a lost cycle")
{
    Rig rig(link::Transport::I2c);
    REQUIRE(rig.toCyclic());
    const EngineCounters before = rig.engine.counters();
    rig.bus.injectNext({aux_test::BusFault::Kind::PartialRead, 6});
    rig.tick();
    rig.tick();
    CHECK(rig.engine.counters().header_errors == before.header_errors + 1U);
    CHECK(rig.engine.counters().lost_cycles == before.lost_cycles + 1U);
    for (int i = 0; i < 5; ++i) {
        rig.tick();
    }
    CHECK(rig.engine.counters().lost_cycles == before.lost_cycles + 1U);
    CHECK(rig.engine.state() == LinkState::Cyclic);
}

TEST_CASE("aux conformance (DriveLink): a packed transfer the aux did not expect")
{
    for (const link::Transport transport : kTransports) {
        CAPTURE(static_cast<int>(transport));
        Rig rig(transport);
        REQUIRE(rig.tickUntil([&] { return rig.engine.state() == LinkState::Hello; }, 10));
        rig.tick();
        rig.tick();
        // The aux misses a command that announced a mailbox exchange: the next
        // transfer is packed, and the aux did not expect it.
        rig.bus.injectNext({aux_test::BusFault::Kind::DropRequest});
        rig.tick();
        rig.tick();
        CHECK(rig.slave->stats().unexpected_packed >= 1U);
        REQUIRE(rig.toCyclic());
        CHECK(rig.slave->activeEpoch() == rig.engine.epoch());
    }
}

TEST_CASE("aux conformance (DriveLink): an aux reset, disarmed and armed")
{
    for (const link::Transport transport : kTransports) {
        CAPTURE(static_cast<int>(transport));
        Rig rig(transport);
        REQUIRE(rig.toCyclic());
        rig.bootAux(identity(0x2222));
        REQUIRE(rig.tickUntil([&] { return rig.engine.state() != LinkState::Cyclic; }, 5));
        uint16_t old_session = 0;
        uint16_t new_session = 0;
        CHECK(rig.engine.takeAuxReset(old_session, new_session));
        CHECK_FALSE(rig.engine.takeLinkLost());
        REQUIRE(rig.toCyclic());
        CHECK(rig.slave->activeEpoch() == rig.engine.epoch());

        rig.engine.setArmed(true);
        rig.tick();
        rig.bootAux(identity(0x3333));
        REQUIRE(rig.tickUntil([&] { return rig.engine.state() != LinkState::Cyclic; }, 5));
        CHECK(rig.engine.takeLinkLost());
        CHECK(rig.engine.resetCount() == 2U);
        rig.engine.setArmed(false);
        REQUIRE(rig.toCyclic());
    }
}

TEST_CASE("aux conformance (DriveLink): a cut request direction while armed (the timeout)")
{
    for (const link::Transport transport : kTransports) {
        CAPTURE(static_cast<int>(transport));
        Rig rig(transport);
        REQUIRE(rig.toCyclic());
        rig.engine.setArmed(true);
        for (int i = 0; i < 3; ++i) {
            rig.tick();
        }
        CHECK_FALSE(rig.engine.takeLinkLost());
        // MOSI or SDA cut: the aux gets nothing, its replies still come but
        // echo no request, so none is good (the SEQ rule) and DriveLink's own
        // timeout reports the lost link; the aux's watchdog trips on the same
        // timeout. The watchdog flag is never seen here: the next case.
        rig.bus.setPersistentFault({aux_test::BusFault::Kind::DropRequest});
        bool lost = false;
        for (int i = 0; i < rig.engine.effectiveTimeoutMs() + 3 && !lost; ++i) {
            rig.tick();
            lost = rig.engine.takeLinkLost();
        }
        CHECK(lost);
        CHECK(rig.engine.state() == LinkState::Down);
        CHECK(rig.slave->counters().watchdog_trips == 1U);
        rig.bus.clearPersistentFault();
        rig.engine.setArmed(false);
        REQUIRE(rig.toCyclic());
    }
}

TEST_CASE("aux conformance (DriveLink): a stalled DriveLink loop while armed (the watchdog flag)")
{
    for (const link::Transport transport : kTransports) {
        CAPTURE(static_cast<int>(transport));
        Rig rig(transport);
        REQUIRE(rig.toCyclic());
        rig.engine.setArmed(true);
        for (int i = 0; i < 3; ++i) {
            rig.tick();
        }
        CHECK_FALSE(rig.engine.takeLinkLost());
        // No exchange for longer than the timeout: the aux trips. Its
        // replies stay good, so DriveLink's own timeout never fires (that
        // would restart the session); the tripped flag after a command of
        // this arm generation reports the lost link.
        rig.bus.advanceAndPoll(static_cast<uint32_t>(rig.engine.effectiveTimeoutMs()) * 1000U + 2000U, 1000);
        CHECK(rig.slave->counters().watchdog_trips == 1U);
        REQUIRE(rig.tickUntil([&] { return rig.engine.takeLinkLost(); }, 3));
        CHECK(rig.engine.state() == LinkState::Cyclic);
        rig.engine.setArmed(false);
    }
}

TEST_CASE("aux conformance (DriveLink): mailbox retries under loss")
{
    for (const link::Transport transport : kTransports) {
        CAPTURE(static_cast<int>(transport));
        LargeBoard large(transport);
        Rig rig(large.board, espChannels());
        // Every third exchange lost while the session comes up.
        int i = 0;
        REQUIRE(rig.tickUntil(
            [&] {
                if (++i % 3 == 0) {
                    rig.bus.injectNext({aux_test::BusFault::Kind::DropBoth});
                }
                return rig.engine.state() == LinkState::Cyclic;
            },
            3000));
        const link::Counters aux = rig.slave->counters();
        const ac::SlaveStats stats = rig.slave->stats();
        // Losses show as duplicates or out-of-order fragments; the window
        // recovered them all.
        CHECK(aux.mailbox_duplicates + stats.mailbox_out_of_order > 0U);
        CHECK(stats.mailbox_dropped == 0U);
        CHECK(rig.engine.hello().pin_count == link::kMaxPins);
        CHECK(rig.slave->activeEpoch() == rig.engine.epoch());
    }
}
