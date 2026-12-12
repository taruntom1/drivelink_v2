// AuxLinkEngine (mod_aux_link): DriveLink's side of the aux link against the
// aux's own LinkSlave (aux_controller/common) over FakeBus, and against a
// scripted aux for answers a correct aux never gives.

#include "doctest.h"

#include <cstring>
#include <atomic>
#include <functional>
#include <memory>
#include <thread>
#include <vector>

#include "aux_bus_adapter.hpp"
#include "aux_link_rig.hpp"
#include "aux_test/fake_bus.hpp"
#include "aux_test/fake_hal.hpp"
#include "aux_test/test_boards.hpp"
#include "drivelink/aux_common/link_slave.hpp"
#include "drivelink/protocol/aux_link/transfer.hpp"
#include "mod_aux_link/engine.hpp"

using namespace mod_aux_link;
using namespace aux_link_test;

namespace {

/// A minimal aux written from the spec, for answers LinkSlave never gives:
/// SPI framing, node 0, always the empty image. `respond` answers each
/// request: it returns the response id and fills the body.
class ScriptedAux final : public mod_bus::Bus {
public:
    using Responder = std::function<uint8_t(uint8_t request, std::vector<uint8_t> &body)>;

    explicit ScriptedAux(Responder respond) : m_respond(std::move(respond)) { prepare(); }

    mod_bus::Framing framing() const override { return mod_bus::Framing::Spi; }
    bool attach(uint8_t) override { return true; }
    void detach(uint8_t) override {}
    uint32_t exchangeTimeUs(size_t, size_t) const override { return 100; }

    bool start(uint8_t, std::span<const uint8_t> tx, size_t rx_len) override
    {
        m_rx.assign(m_prepared.begin(), m_prepared.end());
        m_rx.resize(rx_len, 0);
        m_now += 1000;

        link::FrameHeader header;
        link::CyclicCommand command;
        link::Image image = link::Image::Configured;
        const link::Layout empty;
        const link::TransferGeometry g = link::transferGeometry(link::Transport::Spi, empty);
        if (link::decodeRequest(empty, 0, tx.data(), tx.size(), header, command, image) == link::FrameError::None) {
            m_cyc_seq = header.seq;
            if ((command.flags & link::command_flag::kNewSession) != 0U) {
                m_mailbox.reset();
            }
            if (m_expect_packed && tx.size() >= g.rxBytes(true)) {
                link::FrameHeader mh;
                link::Fragment f;
                if (link::decodeMailbox(tx.data() + g.rx_mailbox_offset, link::kMailboxFrameBytes,
                                        link::Kind::MailboxRequest, 0, mh, f) == link::FrameError::None) {
                    m_mbx_seq = mh.seq;
                    m_mailbox.incoming(f);
                }
            }
            if (m_mailbox.hasMessage()) {
                std::vector<uint8_t> body;
                const uint8_t id = m_respond(m_mailbox.messageId(), body);
                m_mailbox.release();
                if (id != 0U) {
                    (void)m_mailbox.send(id, body.data(), body.size());
                }
            }
            m_expect_packed = (command.flags & link::command_flag::kMailboxFollows) != 0U;
        }
        prepare();
        return true;
    }

    mod_bus::Exchange poll(uint8_t) override
    {
        mod_bus::Exchange e;
        e.status = mod_bus::ExchangeStatus::Done;
        e.rx = m_rx;
        e.start_us = m_now;
        e.have_start = true;
        return e;
    }

    int64_t now() const { return m_now; }

private:
    void prepare()
    {
        const link::Layout empty;
        link::CyclicState state;
        state.session_id = 0x0042;
        state.status = link::status_flag::kUnconfigured;
        if (m_mailbox.sending()) {
            state.status = static_cast<uint8_t>(state.status | link::status_flag::kMailboxPending);
        }
        std::array<uint8_t, link::kMaxStateFrameBytes> cyc{};
        const size_t n = link::encodeState(empty, 0, m_cyc_seq, state, cyc.data(), cyc.size());
        std::array<uint8_t, link::kMailboxFrameBytes> mbx{};
        std::span<const uint8_t> mbx_span;
        if (m_expect_packed) {
            const link::Fragment f = m_mailbox.outgoing();
            (void)link::encodeMailbox(mbx.data(), mbx.size(), {link::Kind::MailboxReply, 0, m_mbx_seq}, f);
            mbx_span = mbx;
        }
        std::array<uint8_t, link::kMaxTransferBytes> out{};
        const size_t len = link::packReply(link::Transport::Spi, empty, {cyc.data(), n}, mbx_span, out.data(), out.size());
        m_prepared.assign(out.begin(), out.begin() + static_cast<std::ptrdiff_t>(len));
    }

    Responder m_respond;
    link::MailboxEndpoint m_mailbox;
    std::vector<uint8_t> m_prepared;
    std::vector<uint8_t> m_rx;
    uint8_t m_cyc_seq = 0;
    uint8_t m_mbx_seq = 0;
    bool m_expect_packed = false;
    int64_t m_now = 1000;
};

std::vector<uint8_t> helloBody(uint8_t link_version = link::kVersion)
{
    link::Hello hello;
    hello.fw_major = kMajor;
    hello.fw_minor = kMinor;
    hello.fw_patch = kPatch;
    hello.max_channels = 4;
    hello.max_command_bytes = 77;
    hello.max_state_bytes = 141;
    std::vector<uint8_t> body(link::kMaxHelloBytes);
    body.resize(link::encodeHello(hello, body.data(), body.size()));
    body[0] = link_version;
    return body;
}

void tickScripted(AuxLinkEngine &engine, ScriptedAux &aux, int ticks)
{
    for (int i = 0; i < ticks; ++i) {
        engine.poll(aux.now());
        engine.startExchange(aux.now());
    }
}

} // namespace

TEST_CASE("aux link engine: bring-up to cyclic on SPI and I2C")
{
    for (const link::Transport transport : {link::Transport::Spi, link::Transport::I2c}) {
        CAPTURE(static_cast<int>(transport));
        Rig rig(transport);
        CHECK(rig.engine.state() == LinkState::Down);
        REQUIRE(rig.tickUntil([&] { return rig.engine.state() == LinkState::Hello; }, 10));
        REQUIRE(rig.tickUntil([&] { return rig.engine.state() == LinkState::Configuring; }));
        REQUIRE(rig.toCyclic());
        CHECK(rig.engine.helloValid());
        CHECK(rig.engine.hello().build_id == 0xB0B0CAFE);
        CHECK(rig.engine.linkVersion() == link::kVersion);
        CHECK_FALSE(rig.engine.versionMismatch());
        CHECK(rig.engine.epoch() != 0U);
        CHECK(rig.slave->activeEpoch() == rig.engine.epoch());
        CHECK(rig.slave->wireLayout() == layoutFor(transport));
        CHECK_FALSE(rig.slave->pendingLayoutSwitch());
        // A while of cyclic exchanges: no lost cycle, every reply good.
        const EngineCounters before = rig.engine.counters();
        for (int i = 0; i < 50; ++i) {
            rig.tick();
        }
        CHECK(rig.engine.state() == LinkState::Cyclic);
        CHECK(rig.engine.counters().lost_cycles == before.lost_cycles);
        CHECK(rig.engine.counters().good_cycles == before.good_cycles + 50U);
        CHECK(rig.engine.replyAgeUs(rig.now()) <= 2 * kPeriodUs);
        CHECK(rig.engine.counters().crc_errors == 0U);
        CHECK(rig.engine.counters().request_retries == 0U);
    }
}

TEST_CASE("aux link engine: a node without channels runs cyclic on the empty image")
{
    Rig rig(link::Transport::Spi, false);
    REQUIRE(rig.toCyclic());
    CHECK(rig.engine.epoch() == 0U);
    CHECK(rig.slave->activeEpoch() == 0U);
    // (The very first reply echoes no request of ours: one lost cycle.)
    const uint32_t lost = rig.engine.counters().lost_cycles;
    for (int i = 0; i < 20; ++i) {
        rig.tick();
    }
    CHECK(rig.engine.state() == LinkState::Cyclic);
    CHECK(rig.engine.counters().lost_cycles == lost);
}

TEST_CASE("aux link engine: the new-session flag until a reply echoes it, then the mailbox")
{
    Rig rig(link::Transport::Spi);
    const link::Layout empty;
    link::CyclicCommand command;
    rig.tick();
    REQUIRE(rig.adapter.lastCommand(command, empty, rig.node));
    CHECK((command.flags & link::command_flag::kNewSession) != 0U);
    CHECK((command.flags & link::command_flag::kMailboxFollows) == 0U);
    // The first reply echoes the aux's boot SEQ; the second echoes the first
    // flagged command, which ends the new session.
    REQUIRE(rig.tickUntil([&] { return rig.engine.state() == LinkState::Hello; }, 5));
    rig.tick();
    REQUIRE(rig.adapter.lastCommand(command, empty, rig.node));
    CHECK((command.flags & link::command_flag::kNewSession) == 0U);
    CHECK((command.flags & link::command_flag::kMailboxFollows) != 0U);
}

TEST_CASE("aux link engine: the START switch")
{
    Rig rig(link::Transport::Spi);
    REQUIRE(rig.tickUntil([&] { return rig.slave->pendingLayoutSwitch(); }));
    // The aux has started the new configuration; DriveLink has START Ok at
    // its next poll. Record the commands from here on.
    const size_t from = rig.adapter.txs.size();
    const uint32_t lost = rig.engine.counters().lost_cycles;
    const auto invalid = rig.adapter.invalid_replies;
    REQUIRE(rig.toCyclic(10));
    const link::Layout empty;
    const link::Layout layout = layoutFor(link::Transport::Spi);
    // Find the first command in the new layout: the switch transfer.
    size_t first_new = 0;
    for (size_t i = from; i < rig.adapter.txs.size(); ++i) {
        link::CyclicCommand c;
        if (FakeBusAdapter::decode(rig.adapter.txs[i], c, layout, rig.node) && c.epoch != 0U) {
            first_new = i;
            break;
        }
    }
    REQUIRE(first_new > from);
    link::CyclicCommand before;
    REQUIRE(FakeBusAdapter::decode(rig.adapter.txs[first_new - 1U], before, empty, rig.node));
    // One more command in the old layout without "mailbox follows" ...
    CHECK((before.flags & link::command_flag::kMailboxFollows) == 0U);
    // ... then the switch transfer, cyclic-only (L bytes).
    const link::TransferGeometry g = link::transferGeometry(link::Transport::Spi, layout);
    CHECK(rig.adapter.packed_tx_bytes == g.rxBytes(true));
    CHECK(rig.adapter.packed_rx_bytes == g.txBytes(true));
    CHECK(rig.adapter.txs[first_new].size() == g.rxBytes(false));
    link::CyclicCommand sw;
    REQUIRE(FakeBusAdapter::decode(rig.adapter.txs[first_new], sw, layout, rig.node));
    CHECK((sw.flags & link::command_flag::kMailboxFollows) == 0U);
    CHECK(sw.epoch == rig.engine.epoch());
    // Its old-layout reply was ignored: no lost cycle.
    CHECK(rig.engine.counters().lost_cycles == lost);
    CHECK(rig.adapter.invalid_replies == invalid); // ignored switch reply is not driver evidence
    CHECK(rig.slave->wireEpoch() == rig.engine.epoch());
}

TEST_CASE("aux link engine: a new epoch for every CONFIGURE, sent while disarmed")
{
    Rig rig(link::Transport::I2c);
    REQUIRE(rig.toCyclic());
    const uint16_t first = rig.engine.epoch();
    const uint16_t timeout = rig.engine.effectiveTimeoutMs();
    // An explicit timeout reaches the aux by a new CONFIGURE.
    rig.engine.setTiming(kPeriodUs, static_cast<uint16_t>(timeout + 20U));
    CHECK(rig.engine.effectiveTimeoutMs() == timeout + 20U);
    rig.tick();
    CHECK(rig.engine.state() == LinkState::Configuring);
    REQUIRE(rig.toCyclic());
    CHECK(rig.engine.epoch() != first);
    CHECK(rig.engine.epoch() != 0U);
    CHECK(rig.slave->activeEpoch() == rig.engine.epoch());

    // Armed, a change waits for the disarm.
    rig.engine.setForced(0, true);
    rig.engine.setArmed(true);
    const uint16_t second = rig.engine.epoch();
    rig.engine.setTiming(kPeriodUs, static_cast<uint16_t>(timeout + 40U));
    for (int i = 0; i < 20; ++i) {
        rig.tick();
    }
    CHECK(rig.engine.state() == LinkState::Cyclic);
    CHECK(rig.engine.epoch() == second);
    rig.engine.setArmed(false);
    REQUIRE(rig.tickUntil([&] { return rig.engine.epoch() != second && rig.engine.state() == LinkState::Cyclic; }));
}

TEST_CASE("aux link engine: force bits and the arm generation in every command")
{
    Rig rig(link::Transport::Spi);
    REQUIRE(rig.toCyclic());
    const link::Layout layout = layoutFor(link::Transport::Spi);
    link::CyclicCommand command;
    rig.engine.setForced(0, true);
    rig.engine.setForced(1, true); // the encoder: not a motor, never on the wire
    rig.engine.setDuty(0, -16384);
    rig.engine.setServo(2, 1500, 1400);
    rig.tick();
    REQUIRE(rig.adapter.lastCommand(command, layout, rig.node));
    CHECK(command.force_mask == 0x0001U);
    CHECK(command.channels[0].duty == -16384);
    CHECK(command.channels[2].output_us == 1500);
    CHECK(command.channels[2].fallback_us == 1400);
    const uint16_t gen = command.arm_gen;
    rig.engine.setArmed(true);
    rig.engine.setForced(0, false);
    rig.engine.setDuty(0, -32768); // malformed on the wire: sent as -32767
    rig.tick();
    REQUIRE(rig.adapter.lastCommand(command, layout, rig.node));
    CHECK(command.arm_gen == static_cast<uint16_t>(gen + 1U));
    CHECK(command.force_mask == 0U);
    CHECK(command.channels[0].duty == -32767);
    rig.engine.setArmed(false);
    rig.engine.setArmed(true);
    rig.tick();
    REQUIRE(rig.adapter.lastCommand(command, layout, rig.node));
    CHECK(command.arm_gen == static_cast<uint16_t>(gen + 2U));
    CHECK(rig.engine.state() == LinkState::Cyclic);
    CHECK_FALSE(rig.engine.takeLinkLost());
}

TEST_CASE("aux link engine: the servo output and fallback halves are set apart")
{
    Rig rig(link::Transport::Spi);
    REQUIRE(rig.toCyclic());
    const link::Layout layout = layoutFor(link::Transport::Spi);
    link::CyclicCommand command;
    rig.engine.setServo(2, 1500, 1400);
    rig.engine.setServoOutput(2, 0);
    rig.tick();
    REQUIRE(rig.adapter.lastCommand(command, layout, rig.node));
    CHECK(command.channels[2].output_us == 0);
    CHECK(command.channels[2].fallback_us == 1400);
    rig.engine.setServoFallback(2, 1600);
    rig.engine.setServoOutput(2, 1700);
    rig.tick();
    REQUIRE(rig.adapter.lastCommand(command, layout, rig.node));
    CHECK(command.channels[2].output_us == 1700);
    CHECK(command.channels[2].fallback_us == 1600);

    // A monitor stopping the output while the loop moves the fallback: the
    // last stop always wins, whatever the interleaving.
    std::atomic<bool> go{false};
    std::thread monitor([&] {
        while (!go.load()) {
        }
        for (int i = 0; i < 20000; ++i) {
            rig.engine.setServoOutput(2, static_cast<uint16_t>(i % 2 == 0 ? 1500 : 0));
        }
        rig.engine.setServoOutput(2, 0);
    });
    go.store(true);
    for (int i = 0; i < 20000; ++i) {
        rig.engine.setServoFallback(2, static_cast<uint16_t>(1000 + i % 1000));
    }
    monitor.join();
    rig.tick();
    REQUIRE(rig.adapter.lastCommand(command, layout, rig.node));
    CHECK(command.channels[2].output_us == 0);
    CHECK(command.channels[2].fallback_us == 1999);
}

TEST_CASE("aux link engine: encoder sample times on DriveLink's clock")
{
    Rig rig(link::Transport::Spi);
    rig.bus.setProcDelayUs(70);
    REQUIRE(rig.toCyclic());
    rig.hal.counts[1] = 1234;
    rig.tick();
    rig.tick();
    rig.engine.poll(rig.now());
    const ChannelReading &r = rig.engine.reading(1);
    CHECK(r.fresh);
    CHECK(r.count == 1234);
    // The aux sampled 70 µs after the start of the exchange before the one
    // that carried this reply.
    REQUIRE(rig.adapter.starts.size() >= 2U);
    CHECK(r.sample_us == rig.adapter.starts[rig.adapter.starts.size() - 2U] + 70);
    CHECK_FALSE(r.fault);
}

TEST_CASE("aux link engine: the previous-request sequence rule")
{
    Rig rig(link::Transport::Spi);
    REQUIRE(rig.toCyclic());
    // The aux misses one request: the next reply still echoes the one before.
    rig.bus.injectNext({aux_test::BusFault::Kind::DropRequest});
    rig.tick(); // the request is lost
    rig.tick(); // that exchange's reply was prepared before: still good
    const EngineCounters before = rig.engine.counters();
    const auto valid = rig.adapter.valid_replies;
    const auto invalid = rig.adapter.invalid_replies;
    rig.tick(); // the next reply: no echo of the lost request
    CHECK(rig.engine.counters().seq_errors == before.seq_errors + 1U);
    CHECK(rig.engine.counters().lost_cycles == before.lost_cycles + 1U);
    CHECK(rig.adapter.valid_replies == valid + 1U); // stale sequence, intact frame
    CHECK(rig.adapter.invalid_replies == invalid);
    CHECK_FALSE(rig.engine.reading(1).fresh);
    rig.tick();
    CHECK(rig.engine.counters().lost_cycles == before.lost_cycles + 1U);
    CHECK(rig.engine.reading(1).fresh);
    CHECK(rig.engine.state() == LinkState::Cyclic);
}

TEST_CASE("aux link engine: lost cycles only count until the effective timeout")
{
    Rig rig(link::Transport::Spi);
    REQUIRE(rig.toCyclic());
    const uint16_t timeout = rig.engine.effectiveTimeoutMs();
    rig.bus.setPersistentFault({aux_test::BusFault::Kind::DropBoth});
    const uint32_t lost = rig.engine.counters().lost_cycles;
    for (int i = 0; i < timeout - 1; ++i) {
        rig.tick();
    }
    CHECK(rig.engine.state() == LinkState::Cyclic);
    CHECK(rig.engine.counters().lost_cycles > lost);
    REQUIRE(rig.tickUntil([&] { return rig.engine.state() == LinkState::Down; }, 5));
    CHECK_FALSE(rig.engine.takeLinkLost()); // disarmed
    rig.bus.clearPersistentFault();
    REQUIRE(rig.toCyclic());
}

TEST_CASE("aux link engine: a late or refused exchange is a lost cycle")
{
    Rig rig(link::Transport::I2c);
    REQUIRE(rig.toCyclic());
    EngineCounters before = rig.engine.counters();
    rig.adapter.late_polls = 1;
    rig.tick();
    rig.tick();
    CHECK(rig.engine.counters().reply_late == before.reply_late + 1U);
    CHECK(rig.engine.counters().lost_cycles >= before.lost_cycles + 1U);
    before = rig.engine.counters();
    rig.adapter.refuse_next = true;
    rig.tick();
    CHECK(rig.engine.counters().bus_errors == before.bus_errors + 1U);
    REQUIRE(rig.toCyclic(20));
    for (int i = 0; i < 5; ++i) {
        rig.tick();
    }
    CHECK(rig.engine.state() == LinkState::Cyclic);
}

TEST_CASE("aux link engine: a pending exchange is polled again; nothing starts until it ends")
{
    Rig rig(link::Transport::I2c);
    REQUIRE(rig.toCyclic());
    rig.adapter.late_polls = 3;
    rig.tick(); // starts the exchange that stays pending for three polls
    const EngineCounters before = rig.engine.counters();
    const size_t sent = rig.adapter.txs.size();
    for (int i = 0; i < 3; ++i) {
        rig.tick();
    }
    CHECK(rig.adapter.txs.size() == sent);
    CHECK(rig.adapter.starts_while_pending == 0);
    CHECK(rig.engine.counters().reply_late == before.reply_late + 1U);
    CHECK(rig.engine.counters().lost_cycles == before.lost_cycles + 3U);
    CHECK(rig.engine.counters().bus_errors == before.bus_errors);
    // It ends: its late reply is discarded and the next exchange starts.
    rig.tick();
    CHECK(rig.adapter.txs.size() == sent + 1U);
    CHECK(rig.engine.counters().good_cycles == before.good_cycles);
    for (int i = 0; i < 5; ++i) {
        rig.tick();
    }
    CHECK(rig.engine.state() == LinkState::Cyclic);
    CHECK(rig.engine.counters().good_cycles > before.good_cycles);
    CHECK(rig.adapter.starts_while_pending == 0);
}

TEST_CASE("aux link engine: armed while not cyclic is a lost link, and nothing is configured armed")
{
    Rig rig(link::Transport::Spi);
    REQUIRE(rig.toCyclic());
    // The aux reboots while disarmed, and an ARM races the restart (the core
    // checks LinkDown before the node raises it).
    rig.bootAux(identity(0x2222));
    REQUIRE(rig.tickUntil([&] { return rig.engine.state() != LinkState::Cyclic; }, 5));
    CHECK_FALSE(rig.engine.takeLinkLost());
    rig.engine.setArmed(true);
    rig.tick();
    CHECK(rig.engine.takeLinkLost());
    // Armed, the session gets through HELLO and waits: no CONFIGURE, START
    // or switch, and the lost link stays reported at every poll.
    for (int i = 0; i < 200; ++i) {
        rig.tick();
        REQUIRE(rig.engine.state() != LinkState::Cyclic);
        REQUIRE(rig.engine.takeLinkLost());
    }
    CHECK(rig.engine.state() == LinkState::Configuring);
    CHECK(rig.engine.helloValid());
    CHECK(rig.engine.epoch() == 0U);
    CHECK(rig.slave->activeEpoch() == 0U);
    CHECK_FALSE(rig.slave->pendingLayoutSwitch());
    // Disarmed, it configures.
    rig.engine.setArmed(false);
    REQUIRE(rig.toCyclic());
    CHECK(rig.slave->activeEpoch() == rig.engine.epoch());
    CHECK_FALSE(rig.engine.takeLinkLost());
}

TEST_CASE("aux link engine: arming during a reconfiguration never switches while armed")
{
    // Arm at every tick of a reconfiguration: whatever is in flight, the
    // epoch on the wire never changes while armed, and every poll that
    // leaves the link not cyclic reports the lost link.
    int lost_runs = 0;
    for (int at = 0; at < 60; ++at) {
        CAPTURE(at);
        Rig rig(link::Transport::I2c);
        REQUIRE(rig.toCyclic());
        rig.engine.setTiming(kPeriodUs, static_cast<uint16_t>(rig.engine.effectiveTimeoutMs() + 20U));
        for (int i = 0; i < at; ++i) {
            rig.tick();
        }
        const uint16_t armed_epoch = rig.engine.epoch();
        rig.engine.setArmed(true);
        bool lost = false;
        for (int i = 0; i < 60; ++i) {
            rig.tick();
            const bool lost_now = rig.engine.takeLinkLost();
            lost = lost || lost_now;
            if (rig.engine.state() != LinkState::Cyclic) {
                REQUIRE(lost_now);
            }
            const uint16_t epoch = rig.engine.epoch();
            REQUIRE((epoch == armed_epoch || epoch == 0U));
        }
        lost_runs += lost ? 1 : 0;
    }
    CHECK(lost_runs > 0);
    CHECK(lost_runs < 60);
}

TEST_CASE("aux link engine: an aux reset restarts the session and is reported")
{
    Rig rig(link::Transport::Spi);
    REQUIRE(rig.toCyclic());
    rig.bootAux(identity(0x2002));
    REQUIRE(rig.tickUntil([&] { return rig.engine.state() != LinkState::Cyclic; }, 5));
    uint16_t old_session = 0;
    uint16_t new_session = 0;
    REQUIRE(rig.engine.takeAuxReset(old_session, new_session));
    CHECK(old_session == 0x1001);
    CHECK(new_session == 0x2002);
    CHECK(rig.engine.resetCount() == 1U);
    CHECK_FALSE(rig.engine.takeLinkLost()); // disarmed
    REQUIRE(rig.toCyclic());

    // Armed, it is a lost link.
    rig.engine.setArmed(true);
    rig.tick();
    rig.bootAux(identity(0x3003));
    REQUIRE(rig.tickUntil([&] { return rig.engine.state() != LinkState::Cyclic; }, 5));
    CHECK(rig.engine.takeLinkLost());
    CHECK(rig.engine.resetCount() == 2U);
}

TEST_CASE("aux link engine: an empty or unconfigured reply restarts a running session")
{
    Rig rig(link::Transport::I2c);
    REQUIRE(rig.toCyclic());
    // The same aux drops its configuration without a new session id.
    rig.bootAux(identity(0x1001));
    REQUIRE(rig.tickUntil([&] { return rig.engine.state() != LinkState::Cyclic; }, 5));
    CHECK(rig.engine.resetCount() == 0U);
    REQUIRE(rig.toCyclic());
}

TEST_CASE("aux link engine: armed, the reply flags and the timeout report a lost link")
{
    Rig rig(link::Transport::Spi);
    REQUIRE(rig.toCyclic());
    rig.engine.setForced(0, true);
    rig.engine.setArmed(true);
    rig.tick();
    rig.tick();
    CHECK_FALSE(rig.engine.takeLinkLost());

    // DriveLink's loop stalls past the aux timeout: the aux trips, and its
    // replies keep the latch with the same arm generation.
    rig.bus.advanceAndPoll(static_cast<uint32_t>(rig.engine.effectiveTimeoutMs()) * 1000U + 2000U, 1000);
    REQUIRE(rig.tickUntil([&] { return rig.engine.takeLinkLost(); }, 3));

    // A fresh arm generation releases the latch.
    rig.engine.setArmed(false);
    REQUIRE(rig.toCyclic());
    rig.engine.setArmed(true);
    for (int i = 0; i < 5; ++i) {
        rig.tick();
    }
    CHECK_FALSE(rig.engine.takeLinkLost());

    // Every exchange lost while armed: the timeout reports it.
    rig.bus.setPersistentFault({aux_test::BusFault::Kind::DropBoth});
    REQUIRE(rig.tickUntil([&] { return rig.engine.state() == LinkState::Down; }, rig.engine.effectiveTimeoutMs() + 5));
    CHECK(rig.engine.takeLinkLost());
}

TEST_CASE("aux link engine: armed, a reply in another epoch reports a lost link")
{
    Rig rig(link::Transport::Spi);
    REQUIRE(rig.toCyclic());
    rig.engine.setForced(0, true);
    rig.engine.setArmed(true);
    rig.tick();
    rig.tick();
    CHECK_FALSE(rig.engine.takeLinkLost());
    const link::Layout layout = layoutFor(link::Transport::Spi);
    rig.adapter.rewrite_reply = [&](std::vector<uint8_t> &rx) {
        link::FrameHeader header;
        link::CyclicState state;
        link::Image image = link::Image::Configured;
        if (link::decodeReply(layout, rig.node, rx.data(), rx.size(), header, state, image) ==
            link::FrameError::None) {
            state.epoch = static_cast<uint16_t>(state.epoch + 1U);
            (void)link::encodeState(layout, rig.node, header.seq, state, rx.data(), rx.size());
        }
    };
    rig.tick(); // polls the last reply as it was; the next one is rewritten
    const uint32_t good = rig.engine.counters().good_cycles;
    rig.tick();
    CHECK(rig.engine.takeLinkLost());
    CHECK(rig.engine.counters().good_cycles == good);
    rig.adapter.rewrite_reply = nullptr;
    rig.engine.setArmed(false);
    REQUIRE(rig.toCyclic());
}

TEST_CASE("aux link engine: request stalls are retried, then the session restarts")
{
    Rig rig(link::Transport::Spi);
    REQUIRE(rig.tickUntil([&] { return rig.engine.state() == LinkState::Hello; }, 10));
    rig.tick();
    // The aux vanishes in the middle of HELLO.
    rig.removeAux();
    REQUIRE(rig.tickUntil([&] { return rig.engine.state() == LinkState::Down; },
                          static_cast<int>(link::kRequestStallExchanges * link::kRequestAttempts) + 10));
    CHECK(rig.engine.counters().request_retries == link::kRequestAttempts - 1U);
    // It comes back: a new session reaches cyclic.
    rig.bootAux(identity(0x5005));
    REQUIRE(rig.toCyclic());
}

TEST_CASE("aux link engine: no aux keeps the link down without retries")
{
    Rig rig(link::Transport::I2c);
    rig.removeAux();
    for (int i = 0; i < 100; ++i) {
        rig.tick();
    }
    CHECK(rig.engine.state() == LinkState::Down);
    CHECK(rig.engine.counters().request_retries == 0U);
    CHECK(rig.engine.counters().bus_errors >= 99U); // I2C: no acknowledge
    CHECK(rig.engine.replyAgeUs(rig.now()) == UINT32_MAX);
}

TEST_CASE("aux link engine: a node id mismatch keeps the link down")
{
    Rig rig(link::Transport::Spi, true, 3);
    rig.adapter.route_to = rig.node; // the bus reaches the aux at node 2
    for (int i = 0; i < 50; ++i) {
        rig.tick();
    }
    CHECK(rig.engine.state() == LinkState::Down);
    CHECK(rig.engine.counters().node_id_errors > 0U);
    CHECK(rig.engine.counters().good_cycles == 0U);
}

TEST_CASE("aux link engine: a refused channel holds the link down with its reason")
{
    Rig rig(link::Transport::Spi, false);
    link::ChannelConfig bad = aux_test::motor(0xFE, 0x10); // no such pin
    REQUIRE(rig.engine.addChannel(bad, 0x2405) == 0);
    REQUIRE(rig.tickUntil([&] { return rig.engine.lastRefusal() != 0U; }));
    Refusal refusal;
    REQUIRE(rig.engine.takeRefusal(refusal));
    CHECK(refusal.kind == refusal::kChannel);
    CHECK(refusal.reason == static_cast<uint8_t>(link::ConfigResult::NoSuchPin));
    CHECK(refusal.owner == 0x2405);
    CHECK(rig.engine.channelResult(0) == link::ConfigResult::NoSuchPin);
    CHECK(rig.engine.lastRefusal() == ((refusal::kChannel << 8U) | 2U));
    CHECK(rig.engine.state() == LinkState::Down);
    // After the hold it tries again, and is refused again.
    for (int i = 0; i < 900; ++i) {
        rig.tick();
    }
    CHECK(rig.engine.state() == LinkState::Down);
    REQUIRE(rig.tickUntil([&] { return rig.engine.takeRefusal(refusal); }, 400));
}

TEST_CASE("aux link engine: REJECTED (a motor released at reconfiguration) holds the link down")
{
    Rig rig(link::Transport::Spi);
    REQUIRE(rig.toCyclic());
    // A released motor (no force bit, a fresh arm generation): the aux
    // refuses CONFIGURE while it runs. (The aux types keep their force bits
    // set while disarmed; this test leaves them clear on purpose.)
    rig.engine.setArmed(true);
    rig.engine.setArmed(false);
    rig.engine.setForced(0, false);
    rig.tick();
    rig.engine.setTiming(kPeriodUs, 50);
    Refusal refusal;
    REQUIRE(rig.tickUntil([&] { return rig.engine.takeRefusal(refusal); }));
    CHECK(refusal.kind == refusal::kRejected);
    CHECK(refusal.reason == static_cast<uint8_t>(link::RejectReason::WrongState));
    CHECK(refusal.owner == kWholeRequest);
    CHECK(rig.engine.state() == LinkState::Down);
    // Held down on the empty image, the aux drops its configuration; with the
    // motor forced again the next session succeeds.
    rig.engine.setForced(0, true);
    REQUIRE(rig.toCyclic(2000));
    CHECK(rig.slave->activeEpoch() == rig.engine.epoch());
}

TEST_CASE("aux link engine: another firmware VERSION is a version mismatch")
{
    Rig rig(link::Transport::I2c);
    rig.bootAux(identity(0x1001, kMinor + 1U));
    REQUIRE(rig.tickUntil([&] { return rig.engine.versionMismatch(); }));
    CHECK(rig.engine.state() == LinkState::Down);
    CHECK(rig.engine.helloValid());
    for (int i = 0; i < 1500; ++i) {
        rig.tick();
    }
    CHECK(rig.engine.versionMismatch());
    CHECK(rig.engine.state() != LinkState::Cyclic);
    // The right firmware: the mismatch clears.
    rig.bootAux(identity(0x1002));
    REQUIRE(rig.toCyclic(2000));
    CHECK_FALSE(rig.engine.versionMismatch());
}

TEST_CASE("aux link engine: another link version, UNSUPPORTED and a malformed HELLO (scripted aux)")
{
    SUBCASE("link version 2")
    {
        ScriptedAux aux([](uint8_t, std::vector<uint8_t> &body) {
            body = helloBody(2);
            return link::msg::kHelloResponse;
        });
        AuxLinkEngine engine(aux, EngineConfig{0, kMajor, kMinor, kPatch});
        engine.setTiming(kPeriodUs, 0);
        int ticks = 0;
        while (!engine.versionMismatch() && ticks++ < 200) {
            tickScripted(engine, aux, 1);
        }
        CHECK(engine.versionMismatch());
        CHECK_FALSE(engine.helloValid());
        CHECK(engine.linkVersion() == 2U);
        CHECK(engine.state() == LinkState::Down);
    }
    SUBCASE("UNSUPPORTED")
    {
        ScriptedAux aux([](uint8_t request, std::vector<uint8_t> &body) {
            body.assign(4, 0);
            body.resize(link::encodeUnsupported(request, body.data(), body.size()));
            return link::msg::kUnsupported;
        });
        AuxLinkEngine engine(aux, EngineConfig{0, kMajor, kMinor, kPatch});
        engine.setTiming(kPeriodUs, 0);
        Refusal refusal;
        int ticks = 0;
        while (!engine.takeRefusal(refusal) && ticks++ < 200) {
            tickScripted(engine, aux, 1);
        }
        CHECK(refusal.kind == refusal::kUnsupported);
        CHECK(refusal.reason == link::msg::kHelloRequest);
        CHECK(engine.state() == LinkState::Down);
        CHECK_FALSE(engine.versionMismatch());
    }
    SUBCASE("a malformed HELLO")
    {
        ScriptedAux aux([](uint8_t, std::vector<uint8_t> &body) {
            body = helloBody();
            body.pop_back();
            return link::msg::kHelloResponse;
        });
        AuxLinkEngine engine(aux, EngineConfig{0, kMajor, kMinor, kPatch});
        engine.setTiming(kPeriodUs, 0);
        tickScripted(engine, aux, 150);
        CHECK_FALSE(engine.helloValid());
        CHECK_FALSE(engine.versionMismatch());
        CHECK(engine.state() == LinkState::Down);
    }
    SUBCASE("an unknown board, no channels: cyclic diagnostics")
    {
        ScriptedAux aux([](uint8_t, std::vector<uint8_t> &body) {
            body = helloBody();
            return link::msg::kHelloResponse;
        });
        AuxLinkEngine engine(aux, EngineConfig{0, kMajor, kMinor, kPatch});
        engine.setTiming(kPeriodUs, 0);
        tickScripted(engine, aux, 150);
        CHECK(engine.helloValid());
        CHECK(engine.boardMismatch());
        CHECK(engine.state() == LinkState::Cyclic);
    }
}

TEST_CASE("aux link engine: identity mismatch keeps only diagnostic exchanges")
{
    for (bool unknown_id : {false, true}) {
        CAPTURE(unknown_id);
        Rig rig(link::Transport::Spi);
        REQUIRE(rig.toCyclic());
        const auto *expected = rig.board.hardware;
        auto other = *expected;
        other.hash ^= 1U;
        if (unknown_id) {
            other.id = static_cast<drivelink::hwcaps::BoardId>(0xFEFF);
        }
        rig.board.hardware = &other;
        rig.bootAux(identity(0x1002));
        REQUIRE(rig.tickUntil([&] { return rig.engine.boardMismatch(); }));
        REQUIRE(rig.engine.helloValid());
        const uint32_t good = rig.engine.counters().good_cycles;
        for (int i = 0; i < 30; ++i) {
            rig.tick();
        }
        CHECK(rig.engine.counters().good_cycles >= good + 20U);
        CHECK(rig.engine.epoch() == 0U);
        CHECK(rig.slave->activeEpoch() == 0U);
        CHECK_FALSE(rig.slave->pendingLayoutSwitch());
        CHECK(rig.engine.state() == LinkState::Down);
        rig.engine.setArmed(true);
        rig.tick();
        CHECK(rig.engine.takeLinkLost());
        rig.engine.setArmed(false);

        rig.board.hardware = expected;
        rig.bootAux(identity(0x1003));
        REQUIRE(rig.toCyclic());
        CHECK_FALSE(rig.engine.boardMismatch());
        CHECK(rig.slave->activeEpoch() != 0U);
    }
}

TEST_CASE("aux link engine: the timeout floor and TimeoutTooShort")
{
    aux_test::FakeBus bus(link::Transport::Spi);
    FakeBusAdapter adapter(bus);
    adapter.exchange_us = 100;
    AuxLinkEngine engine(adapter, EngineConfig{2, kMajor, kMinor, kPatch});
    // Empty layout on SPI: 16 + 32 bytes each way, so the estimate is 196 µs.
    engine.setTiming(1000, 0);
    CHECK(engine.effectiveTimeoutMs() == 9U); // 3 ms + 5 ms + 0.196 ms, rounded up
    CHECK_FALSE(engine.timeoutTooShort());
    engine.setTiming(1000, 8);
    CHECK(engine.effectiveTimeoutMs() == 8U);
    CHECK(engine.timeoutTooShort());
    engine.setTiming(1000, 9);
    CHECK_FALSE(engine.timeoutTooShort());
    // A slow loop: the floor is over the cap.
    engine.setTiming(400'000, 0);
    CHECK(engine.effectiveTimeoutMs() == kMaxTimeoutMs);
    CHECK(engine.timeoutTooShort());
    engine.setTiming(400'000, 1000);
    CHECK(engine.timeoutTooShort());
    // The layout counts: an encoder channel lengthens the exchange.
    engine.setTiming(10'000, 0);
    const uint16_t before = engine.effectiveTimeoutMs();
    adapter.exchange_us = 2000;
    REQUIRE(engine.addChannel(aux_test::encoder(0x06, 0x07, 0, 3), 1) == 0);
    CHECK(engine.effectiveTimeoutMs() > before);
    // Channels only before the first exchange.
    REQUIRE(adapter.attach(2));
    engine.startExchange(static_cast<int64_t>(bus.now()));
    CHECK(engine.addChannel(aux_test::encoder(0x00, 0x01, 0, 2), 2) == -1);
}
