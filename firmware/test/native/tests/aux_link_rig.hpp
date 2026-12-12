#pragma once

// The AuxLinkEngine test rig: one engine (mod_aux_link) and one aux
// (aux_common's LinkSlave) on a FakeBus, through FakeBusAdapter. Shared by
// the engine tests and the DriveLink half of the conformance suite.

#include <functional>
#include <memory>
#include <vector>

#include "aux_bus_adapter.hpp"
#include "aux_test/fake_bus.hpp"
#include "aux_test/fake_hal.hpp"
#include "aux_test/test_boards.hpp"
#include "doctest.h"
#include "drivelink/aux_common/link_slave.hpp"
#include "drivelink/protocol/aux_link/transfer.hpp"
#include "mod_aux_link/engine.hpp"

namespace aux_link_test {

using namespace mod_aux_link;
namespace link = drivelink::protocol::aux_link;
namespace ac = drivelink::aux_common;

inline constexpr uint16_t kMajor = 0;
inline constexpr uint16_t kMinor = 5;
inline constexpr uint16_t kPatch = 0;
inline constexpr uint32_t kPeriodUs = 1000;

inline ac::SlaveIdentity identity(uint16_t session_id = 0x1001, uint16_t minor = kMinor)
{
    ac::SlaveIdentity id;
    id.fw_major = kMajor;
    id.fw_minor = minor;
    id.fw_patch = kPatch;
    id.build_id = 0xB0B0CAFE;
    id.session_id = session_id;
    return id;
}

inline ac::Board boardFor(link::Transport transport) { return transport == link::Transport::Spi ? aux_test::stmBoard() : aux_test::espBoard(); }

/// The channel set of each test board: a motor, an encoder and a servo.
inline std::vector<link::ChannelConfig> channelsFor(link::Transport transport)
{
    if (transport == link::Transport::Spi) {
        return {aux_test::motor(0x08, 0x10, 20000, 1), aux_test::encoder(0x06, 0x07, 0, 3), aux_test::servo(0x02, 50, 2, drivelink::hwcaps::kNoUnit)};
    }
    return {aux_test::motor(1, 2), aux_test::encoder(3, 4), aux_test::servo(5)};
}

/// One engine and one aux (LinkSlave) on a FakeBus.
struct Rig {
    explicit Rig(link::Transport transport, bool with_channels = true, uint8_t engine_node = 0xFF)
        : Rig(boardFor(transport), with_channels ? channelsFor(transport) : std::vector<link::ChannelConfig>{},
              engine_node)
    {
    }

    Rig(const ac::Board &aux_board, const std::vector<link::ChannelConfig> &channels, uint8_t engine_node = 0xFF,
        uint32_t period_us = kPeriodUs)
        : board(aux_board), bus(aux_board.transport), adapter(bus), node(ac::nodeId(board, 0)),
          engine(adapter, EngineConfig{engine_node == 0xFF ? node : engine_node, kMajor, kMinor, kPatch}),
          period_us(period_us)
    {
        adapter.board = board.hardware;
        bootAux(identity());
        REQUIRE(adapter.attach(engine_node == 0xFF ? node : engine_node));
        uint16_t owner = 0x2400;
        for (const link::ChannelConfig &c : channels) {
            REQUIRE(engine.addChannel(c, owner++) >= 0);
        }
        engine.setTiming(period_us, 0);
    }

    void bootAux(const ac::SlaveIdentity &id)
    {
        if (slave) {
            bus.detach(node);
        }
        slave = std::make_unique<ac::LinkSlave>(board, id, hal);
        REQUIRE(slave->init(bus.now()) == ac::BoardError::None);
        REQUIRE(bus.attach(*slave));
    }

    void removeAux()
    {
        bus.detach(node);
        slave.reset();
    }

    int64_t now() const { return static_cast<int64_t>(bus.now()); }

    void tick()
    {
        engine.poll(now());
        engine.startExchange(now());
        bus.advanceAndPoll(period_us, period_us);
    }

    /// Tick until `done` holds; false if it never does within `max_ticks`.
    bool tickUntil(const std::function<bool()> &done, int max_ticks = 600)
    {
        for (int i = 0; i < max_ticks; ++i) {
            if (done()) {
                return true;
            }
            tick();
        }
        return done();
    }

    bool toCyclic(int max_ticks = 600)
    {
        return tickUntil([&] { return engine.state() == LinkState::Cyclic; }, max_ticks);
    }

    aux_test::FakeHal hal;
    ac::Board board;
    std::unique_ptr<ac::LinkSlave> slave;
    aux_test::FakeBus bus;
    FakeBusAdapter adapter;
    uint8_t node;
    AuxLinkEngine engine;
    uint32_t period_us;
};

inline link::Layout layoutFor(link::Transport transport)
{
    link::Layout l;
    for (const link::ChannelConfig &c : channelsFor(transport)) {
        l.add(c.cls);
    }
    return l;
}


} // namespace aux_link_test
