#include <doctest.h>

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include "aux_test/fake_bus.hpp"
#include "aux_test/fake_hal.hpp"
#include "aux_test/test_boards.hpp"
#include "drivelink/aux_common/link_slave.hpp"

using namespace drivelink::aux_common;
using namespace aux_test;
namespace link = drivelink::protocol::aux_link;

namespace {

/// Build a 48-pin board (maximum HELLO pin table, ~949 B -> 46 fragments) for
/// either SPI or I2C, using ESP-style pools.
struct LargeBoardFixture {
    std::array<link::PinEntry, link::kMaxPins> pins{};
    std::array<uint8_t, 4> spi_transport{50, 51, 52, 53};
    std::array<uint8_t, 2> i2c_transport{50, 51};
    std::array<uint8_t, 2> straps{54, 55};
    std::array<PeripheralPool, 3> pools{
        PeripheralPool{link::PeripheralKind::Mcpwm, 6, 0},
        PeripheralPool{link::PeripheralKind::Ledc, 8, 4},
        PeripheralPool{link::PeripheralKind::Pcnt, 4, 0},
    };
    Board board;

    explicit LargeBoardFixture(link::Transport transport, uint8_t base_id = 0)
    {
        for (size_t i = 0; i < pins.size(); ++i) {
            pins[i] = espPin(static_cast<uint8_t>(i + 1U),
                             i == pins.size() - 1U ? link::pin_flag::kUnsafeAtReset : uint8_t{0});
        }
        board.transport = transport;
        board.node_id_base = base_id != 0U ? base_id : (transport == link::Transport::Spi ? uint8_t{1} : uint8_t{0x28});
        if (transport == link::Transport::Spi) {
            board.transport_pins = spi_transport;
        } else {
            board.transport_pins = i2c_transport;
            board.strap_pins = straps;
        }
        board.driver_enable_pin = 56;
        board.pins = pins;
        board.pools = pools;
        board.max_channels = 16;
        board.limits = {1000, 40000, 40, 400, 1000};
    }
};

SlaveIdentity makeIdentity(link::McuKind mcu, uint16_t session_id = 0x4201)
{
    SlaveIdentity id;
    id.fw_major = 0;
    id.fw_minor = 4;
    id.fw_patch = 0;
    id.build_id = 0x11223344;
    id.mcu = mcu;
    id.unique_id_len = 8;
    id.unique_id = {1, 2, 3, 4, 5, 6, 7, 8};
    id.session_id = session_id;
    return id;
}

/// Transport-agnostic test master speaking the aux link over FakeBus.
struct ConformanceMaster {
    FakeBus &bus;
    uint8_t node_id;
    link::Layout layout;
    uint16_t epoch = 0;
    uint8_t cyc_seq = 0;
    uint8_t mbx_seq = 0;
    link::MailboxEndpoint mailbox;
    bool next_packed = false;
    uint32_t tick_us = 1000;
    uint32_t mbx_errors = 0; ///< packed mailbox replies that failed to decode

    ConformanceMaster(FakeBus &b, uint8_t id) : bus(b), node_id(id) {}

    struct TickResult {
        BusStatus bus_status = BusStatus::Ok;
        link::FrameError cyc_err = link::FrameError::Short;
        link::FrameHeader cyc_header;
        link::CyclicState state;
        link::Image image = link::Image::Configured;
        bool had_mbx = false;
        link::FrameError mbx_err = link::FrameError::None;
        link::FrameHeader mbx_header;
        link::Fragment mbx_frag;
        TimeUs exchange_start = 0;
    };

    TickResult tick(const link::CyclicCommand &cmd_in, bool announce_mbx)
    {
        const bool packed = next_packed;
        link::CyclicCommand cmd = cmd_in;
        cmd.epoch = epoch;
        if (announce_mbx) {
            cmd.flags = static_cast<uint8_t>(cmd.flags | link::command_flag::kMailboxFollows);
        }

        std::array<uint8_t, link::kMaxCommandFrameBytes> cyc_buf{};
        const size_t cyc_len = link::encodeCommand(layout, node_id, ++cyc_seq, cmd, cyc_buf.data(), cyc_buf.size());
        REQUIRE(cyc_len == layout.commandFrameBytes());

        std::array<uint8_t, link::kMailboxFrameBytes> mbx_buf{};
        std::span<const uint8_t> mbx_span;
        if (packed) {
            const link::Fragment f = mailbox.outgoing();
            const size_t n =
                link::encodeMailbox(mbx_buf.data(), mbx_buf.size(), {link::Kind::MailboxRequest, node_id, ++mbx_seq}, f);
            REQUIRE(n == link::kMailboxFrameBytes);
            mbx_span = mbx_buf;
        }

        std::array<uint8_t, kMaxTransferBytes> tx_buf{};
        const size_t tx_len =
            packRequest(bus.transport(), layout, {cyc_buf.data(), cyc_len}, mbx_span, tx_buf.data(), tx_buf.size());
        REQUIRE(tx_len > 0U);

        const TransferGeometry geom = transferGeometry(bus.transport(), layout);
        const size_t rx_len = geom.txBytes(packed);
        const TransferResult tr = bus.transfer(node_id, {tx_buf.data(), tx_len}, rx_len);
        bus.advance(tick_us);

        next_packed = announce_mbx;

        TickResult r;
        r.bus_status = tr.status;
        r.exchange_start = tr.exchange_start;
        if (tr.status != BusStatus::Ok) {
            return r;
        }
        r.cyc_err =
            link::decodeReply(layout, node_id, tr.rx.data(), tr.rx.size(), r.cyc_header, r.state, r.image);
        if (packed) {
            r.had_mbx = true;
            if (tr.rx.size() >= geom.txBytes(true)) {
                r.mbx_err = link::decodeMailbox(tr.rx.data() + geom.tx_mailbox_offset, link::kMailboxFrameBytes,
                                                link::Kind::MailboxReply, node_id, r.mbx_header, r.mbx_frag);
                if (r.mbx_err == link::FrameError::None) {
                    mailbox.incoming(r.mbx_frag);
                }
            } else {
                r.mbx_err = link::FrameError::Short;
            }
            if (r.mbx_err != link::FrameError::None) {
                ++mbx_errors;
            }
        }
        return r;
    }

    /// The motor channels of `l` as a force mask (every motor forced).
    static uint16_t motorMask(const link::Layout &l)
    {
        uint16_t mask = 0;
        for (size_t i = 0; i < l.size(); ++i) {
            if (l.at(i) == link::ChannelClass::Motor) {
                mask = static_cast<uint16_t>(mask | (1U << i));
            }
        }
        return mask;
    }

    /// Switch to `new_layout` and `new_epoch` the way DriveLink does after
    /// START Ok (docs/protocol/aux-link.md, START): one more command at the
    /// old layout that announces no mailbox exchange (running the one already
    /// announced), then the switch transfer at the new layout, cyclic-only,
    /// whose reply (prepared at the old layout) is ignored.
    TickResult switchLayout(const link::Layout &new_layout, uint16_t new_epoch, const link::CyclicCommand &old_cmd,
                            const link::CyclicCommand &new_cmd)
    {
        (void)tick(old_cmd, false);
        REQUIRE_FALSE(next_packed);
        layout = new_layout;
        epoch = new_epoch;
        return tick(new_cmd, false);
    }

    /// Perform the new-session handshake: send kNewSession until a reply's SEQ
    /// echoes a command carrying it, then reset our own mailbox endpoint.
    bool handshakeNewSession(int max_ticks = 20)
    {
        uint8_t first_flagged = 0;
        bool sent = false;
        for (int i = 0; i < max_ticks; ++i) {
            link::CyclicCommand cmd;
            cmd.flags = link::command_flag::kNewSession;
            const auto r = tick(cmd, false);
            if (!sent) {
                first_flagged = cyc_seq;
                sent = true;
            }
            if (r.bus_status == BusStatus::Ok && r.cyc_err == link::FrameError::None &&
                static_cast<uint8_t>(r.cyc_header.seq - first_flagged) < 0x80U && i > 0) {
                mailbox.reset();
                return true;
            }
        }
        return false;
    }

    /// Execute one mailbox request/response transaction, keeping cyclic
    /// commands flowing (`base_cmd` carried on every tick).
    bool request(uint8_t req_id, const uint8_t *body, size_t len, uint8_t &resp_id, std::vector<uint8_t> &resp_body,
                 const link::CyclicCommand &base_cmd = link::CyclicCommand{}, int max_ticks = 250)
    {
        REQUIRE(mailbox.send(req_id, body, len));
        bool got = false;
        for (int i = 0; i < max_ticks; ++i) {
            const bool want = mailbox.wantsExchange() || !got;
            const auto r = tick(base_cmd, want);
            if (r.bus_status == BusStatus::Ok && r.had_mbx && r.mbx_err == link::FrameError::None &&
                mailbox.hasMessage()) {
                resp_id = mailbox.messageId();
                resp_body.assign(mailbox.message(), mailbox.message() + mailbox.messageBytes());
                mailbox.release();
                got = true;
            }
            if (got && !mailbox.wantsExchange() && !next_packed && r.bus_status == BusStatus::Ok &&
                r.cyc_err == link::FrameError::None &&
                (r.state.status & link::status_flag::kMailboxPending) == 0U) {
                return true;
            }
        }
        return got;
    }

    /// Send CONFIGURE + START and switch this master to the new layout/epoch
    /// as soon as the START response arrives (switchLayout). `base_cmd` runs at
    /// the old layout; the switch transfer carries `new_cmd`, by default
    /// `base_cmd` with every motor of the new layout forced (DriveLink
    /// switches while disarmed).
    void configureAndStart(const link::ConfigureRequest &cfg,
                           const link::CyclicCommand &base_cmd = link::CyclicCommand{},
                           std::optional<link::CyclicCommand> new_cmd = std::nullopt)
    {
        std::array<uint8_t, link::kMaxConfigureBytes> cbuf{};
        const size_t clen = link::encodeConfigureRequest(cfg, cbuf.data(), cbuf.size());
        REQUIRE(clen > 0U);
        uint8_t rid = 0;
        std::vector<uint8_t> rbody;
        REQUIRE(request(link::msg::kConfigureRequest, cbuf.data(), clen, rid, rbody, base_cmd));
        REQUIRE(rid == link::msg::kConfigureResponse);
        link::ConfigureResponse cr;
        REQUIRE(link::decodeConfigureResponse(rbody.data(), rbody.size(), cr));
        REQUIRE(cr.accepted());

        std::array<uint8_t, 8> sbuf{};
        const size_t slen = link::encodeStartRequest({cfg.epoch}, sbuf.data(), sbuf.size());
        REQUIRE(mailbox.send(link::msg::kStartRequest, sbuf.data(), slen));
        bool got = false;
        for (int i = 0; i < 250 && !got; ++i) {
            const auto r = tick(base_cmd, true);
            if (r.bus_status == BusStatus::Ok && r.had_mbx && r.mbx_err == link::FrameError::None &&
                mailbox.hasMessage()) {
                REQUIRE(mailbox.messageId() == link::msg::kStartResponse);
                link::StartResponse sr;
                REQUIRE(link::decodeStartResponse(mailbox.message(), mailbox.messageBytes(), sr));
                REQUIRE(sr.result == link::StartResult::Ok);
                REQUIRE(sr.epoch == cfg.epoch);
                mailbox.release();
                got = true;
            }
        }
        REQUIRE(got);

        const link::Layout new_layout = link::layoutOf(cfg);
        link::CyclicCommand first = base_cmd;
        first.force_mask = motorMask(new_layout);
        (void)switchLayout(new_layout, cfg.epoch, base_cmd, new_cmd.value_or(first));
    }
};

// ---- Parameterized conformance runners (SPI and I2C) -----------------------

void runFullBringupAndIo(link::Transport transport)
{
    LargeBoardFixture fix(transport);
    FakeHal hal;
    LinkSlave slave(fix.board, makeIdentity(link::McuKind::Esp32s3, 0x7711), hal);
    REQUIRE(slave.init(1000) == BoardError::None);

    FakeBus bus(transport, 1000);
    bus.setProcDelayUs(65);
    REQUIRE(bus.attach(slave));

    ConformanceMaster m(bus, slave.nodeId());
    REQUIRE(m.handshakeNewSession());

    // 48-pin HELLO (~949 B, 46 fragments): zero duplicates, zero drops without loss!
    uint8_t rid = 0;
    std::vector<uint8_t> body;
    REQUIRE(m.request(link::msg::kHelloRequest, nullptr, 0, rid, body));
    REQUIRE(rid == link::msg::kHelloResponse);
    link::Hello hello;
    REQUIRE(link::decodeHello(body.data(), body.size(), hello));
    CHECK(hello.pin_count == link::kMaxPins);
    CHECK(hello.transport == transport);
    CHECK(slave.counters().mailbox_duplicates == 0);
    CHECK(slave.stats().mailbox_out_of_order == 0);
    CHECK(slave.stats().mailbox_dropped == 0);
    CHECK(m.mailbox.counters().duplicates == 0);

    // Configure motor (ch0), encoder (ch1), servo (ch2), plus a faulted motor (ch3).
    hal.fail_open[3] = true;
    auto cfg = request({motor(1, 2, 20000), encoder(3, 4, 100), servo(5, 50), motor(6, 7, 20000)}, 1, 20);
    m.configureAndStart(cfg);

    // Transition tick + running ticks: verify motor, servo, encoder count,
    // sample_offset_us, and held fault bit on ch3.
    hal.counts[1] = 555;
    link::CyclicCommand cmd;
    cmd.arm_gen = 1;
    cmd.force_mask = 0x0009; // motors 0 and 3 forced (disarmed)
    cmd.channels[2].output_us = 1500;
    cmd.channels[2].fallback_us = 1500;

    (void)m.tick(cmd, false); // switches slave wire layout
    const auto r1 = m.tick(cmd, false);
    REQUIRE(r1.cyc_err == link::FrameError::None);
    CHECK(r1.image == link::Image::Configured);
    CHECK(r1.state.epoch == 1);
    CHECK(r1.state.fault_mask == 0x0008); // ch3 open failed
    CHECK(r1.state.channels[1].count == 555);
    CHECK(r1.state.channels[1].sample_offset_us == 65);
    CHECK_FALSE(hal.enable);

    // Release motor 0 (arm) and drive forward, then reverse across dead-time.
    hal.take();
    cmd.force_mask = 0x0008; // ch0 released, ch3 stays forced (and faulted)
    cmd.channels[0].duty = 16384;
    (void)m.tick(cmd, false); // first drive after START waits 1 PWM period (50 µs), finished by next tick
    (void)m.tick(cmd, false);
    CHECK(hal.enable);
    CHECK(slave.channels().anyMotorReleased());

    // Reverse sign: zero written first, then after 1 PWM period (50 µs) DIR flips.
    hal.take();
    cmd.channels[0].duty = -16384;
    (void)m.tick(cmd, false);
    const auto log_rev = hal.take();
    REQUIRE(!log_rev.empty());
    CHECK(log_rev[0] == "motorWrite 0 0 f");
    // Next tick (1000 µs > 50 µs) finishes the reversal.
    (void)m.tick(cmd, false);
    const auto log_done = hal.take();
    bool saw_reverse = false;
    for (const auto &entry : log_done) {
        if (entry == "motorWrite 0 16384 r") {
            saw_reverse = true;
        }
    }
    CHECK(saw_reverse);
}

void runReconfigGrowingShrinkingAndReboot(link::Transport transport)
{
    LargeBoardFixture fix(transport);
    FakeHal hal;
    LinkSlave slave(fix.board, makeIdentity(link::McuKind::Esp32s3, 0x3301), hal);
    REQUIRE(slave.init(1000) == BoardError::None);

    FakeBus bus(transport, 1000);
    REQUIRE(bus.attach(slave));
    ConformanceMaster m(bus, slave.nodeId());
    REQUIRE(m.handshakeNewSession());

    // Epoch 1: 1 servo (small: cmd 17, state 13).
    auto cfg1 = request({servo(1, 50)}, 1, 30);
    m.configureAndStart(cfg1);
    (void)m.tick(link::CyclicCommand{}, false);
    auto r = m.tick(link::CyclicCommand{}, false);
    REQUIRE(r.cyc_err == link::FrameError::None);
    CHECK(r.state.epoch == 1);

    // Epoch 2: grow to motor + encoder + 2 servos (cmd 23, state 21) while disarmed.
    auto cfg2 = request({motor(1, 2, 20000), encoder(3, 4, 0), servo(5, 50), servo(6, 50)}, 2, 30);
    m.configureAndStart(cfg2);
    link::CyclicCommand disarmed;
    disarmed.force_mask = 0x0001;
    (void)m.tick(disarmed, false);
    r = m.tick(disarmed, false);
    REQUIRE(r.cyc_err == link::FrameError::None);
    CHECK(r.state.epoch == 2);
    CHECK(slave.counters().cyclic_epoch_mismatches == 0);

    // Epoch 3: shrink to 1 motor (cmd 15, state 13) while disarmed.
    auto cfg3 = request({motor(1, 2, 20000)}, 3, 30);
    m.configureAndStart(cfg3, disarmed);
    (void)m.tick(disarmed, false);
    r = m.tick(disarmed, false);
    REQUIRE(r.cyc_err == link::FrameError::None);
    CHECK(r.state.epoch == 3);
    CHECK(slave.counters().cyclic_epoch_mismatches == 0);

    // Mid-reconfig DriveLink reboot: start epoch 4 (slave stays in pending_switch
    // with wire_epoch == 3), then master reboots and sends Empty + kNewSession!
    auto cfg4 = request({motor(1, 2, 20000), servo(5, 50)}, 4, 30);
    std::array<uint8_t, link::kMaxConfigureBytes> cbuf{};
    size_t n = link::encodeConfigureRequest(cfg4, cbuf.data(), cbuf.size());
    uint8_t rid = 0;
    std::vector<uint8_t> body;
    REQUIRE(m.request(link::msg::kConfigureRequest, cbuf.data(), n, rid, body, disarmed));
    std::array<uint8_t, 8> sbuf{};
    n = link::encodeStartRequest({4}, sbuf.data(), sbuf.size());
    REQUIRE(m.request(link::msg::kStartRequest, sbuf.data(), n, rid, body, disarmed));
    REQUIRE(slave.pendingLayoutSwitch());
    REQUIRE(slave.wireEpoch() == 3);

    // Rebooted DriveLink starts fresh with Empty layout + kNewSession.
    m.layout.clear();
    m.epoch = 0;
    REQUIRE(m.handshakeNewSession());
    CHECK(slave.activeEpoch() == 0);
    CHECK(slave.wireEpoch() == 0);
    CHECK_FALSE(slave.pendingLayoutSwitch());
    CHECK_FALSE(slave.channels().configured());
}

void runWatchdogLatchAndRequestCut(link::Transport transport)
{
    LargeBoardFixture fix(transport);
    FakeHal hal;
    LinkSlave slave(fix.board, makeIdentity(link::McuKind::Esp32s3, 0x9901), hal);
    REQUIRE(slave.init(1000) == BoardError::None);

    FakeBus bus(transport, 1000);
    REQUIRE(bus.attach(slave));
    ConformanceMaster m(bus, slave.nodeId());
    REQUIRE(m.handshakeNewSession());

    auto cfg = request({motor(1, 2, 20000), servo(3, 50)}, 1, 10); // 10 ms timeout
    m.configureAndStart(cfg);

    link::CyclicCommand cmd;
    cmd.arm_gen = 0xFFFF; // test u16 wrap-around on release!
    cmd.force_mask = 0;
    cmd.channels[0].duty = 12000;
    cmd.channels[1].output_us = 1800;
    cmd.channels[1].fallback_us = 1500;
    (void)m.tick(cmd, false);
    (void)m.tick(cmd, false);
    REQUIRE(slave.channels().anyMotorReleased());
    REQUIRE(hal.enable);

    // Request-direction cut (MOSI cut on SPI, SDA write cut on I2C) while
    // replies keep arriving every tick!
    hal.take();
    bus.setPersistentFault({BusFault::Kind::DropRequest, BusFault::kLastByte, 0xFF, BusFault::kAnyNode});
    bool saw_trip_flag = false;
    for (int i = 0; i < 15; ++i) {
        const auto r = m.tick(cmd, false);
        REQUIRE(r.bus_status == BusStatus::Ok);
        REQUIRE(r.cyc_err == link::FrameError::None);
        if ((r.state.status & link::status_flag::kWatchdogTripped) != 0U) {
            saw_trip_flag = true;
            break;
        }
    }
    CHECK(saw_trip_flag);
    CHECK_FALSE(hal.enable);
    CHECK_FALSE(slave.channels().anyMotorReleased());
    const auto trip_log = hal.take();
    bool saw_fallback = false;
    for (const auto &entry : trip_log) {
        if (entry == "servoWrite 1 1500") {
            saw_fallback = true;
        }
    }
    CHECK(saw_fallback);

    // Restore request line with the SAME arm_gen (0xFFFF): servos resume
    // immediately (1800 µs), motors stay forced and STATUS bit 0 stays set!
    bus.clearPersistentFault();
    hal.take();
    (void)m.tick(cmd, false);
    const auto r_same = m.tick(cmd, false);
    REQUIRE(r_same.cyc_err == link::FrameError::None);
    CHECK((r_same.state.status & link::status_flag::kWatchdogTripped) != 0U);
    CHECK_FALSE(slave.channels().anyMotorReleased());
    CHECK_FALSE(hal.enable);
    const auto resume_log = hal.take();
    bool saw_servo_resume = false;
    for (const auto &entry : resume_log) {
        if (entry == "servoWrite 1 1800") {
            saw_servo_resume = true;
        }
    }
    CHECK(saw_servo_resume);

    // A new CONFIGURE + START keeps the latch!
    auto cfg2 = request({motor(1, 2, 20000), servo(3, 50)}, 2, 10);
    link::CyclicCommand disarmed = cmd;
    disarmed.force_mask = 0x0001;
    m.configureAndStart(cfg2, disarmed);
    (void)m.tick(cmd, false);
    const auto r_after_start = m.tick(cmd, false);
    REQUIRE(r_after_start.cyc_err == link::FrameError::None);
    CHECK((r_after_start.state.status & link::status_flag::kWatchdogTripped) != 0U);
    CHECK_FALSE(slave.channels().anyMotorReleased());

    // Now bump arm_gen across u16 wrap (0xFFFF -> 0x0000): latch releases!
    cmd.arm_gen = 0x0000;
    (void)m.tick(cmd, false);
    const auto r_rel = m.tick(cmd, false);
    REQUIRE(r_rel.cyc_err == link::FrameError::None);
    CHECK((r_rel.state.status & link::status_flag::kWatchdogTripped) == 0U);
    CHECK(slave.channels().anyMotorReleased());
    CHECK(hal.enable);
}

void runMailboxUnderLossAndUnexpectedPacked(link::Transport transport)
{
    LargeBoardFixture fix(transport);
    FakeHal hal;
    LinkSlave slave(fix.board, makeIdentity(link::McuKind::Esp32s3, 0x5151), hal);
    REQUIRE(slave.init(1000) == BoardError::None);

    FakeBus bus(transport, 1000);
    REQUIRE(bus.attach(slave));
    ConformanceMaster m(bus, slave.nodeId());
    REQUIRE(m.handshakeNewSession());

    // 1. Unexpected packed transfer (design §13):
    // Master announces kMailboxFollows on tick n, but request n is corrupted!
    // Aux prepares an unpacked reply for tick n+1; master clocks a packed
    // transfer on tick n+1. Aux decodes cyclic only, ignores trailing bytes,
    // counts unexpected_packed, and master's mailbox CRC fails so window resends.
    REQUIRE(m.mailbox.send(link::msg::kCountersRequest, nullptr, 0));
    // Corrupt the cyclic frame's CRC byte (not SPI's trailing pad bytes).
    bus.injectNext({BusFault::Kind::CorruptRequestByte, link::kEmptyCyclicFrameBytes - 1U, 0xFF, BusFault::kAnyNode});
    (void)m.tick(link::CyclicCommand{}, true); // request corrupted -> slave missed kMailboxFollows

    // Tick n+1: master sends packed transfer while slave expects unpacked!
    const auto unexp = m.tick(link::CyclicCommand{}, true);
    CHECK(unexp.cyc_err == link::FrameError::None);
    CHECK(unexp.had_mbx);
    CHECK(unexp.mbx_err != link::FrameError::None); // SPI zero-fill / I2C 0xFF fails mailbox check
    CHECK(slave.stats().unexpected_packed == 1);
    CHECK(slave.counters().mailbox_good == 0);

    // Master keeps pumping; window-of-2 go-back resends COUNTERS and succeeds!
    bool got_cnt = false;
    for (int i = 0; i < 40 && !got_cnt; ++i) {
        const auto r = m.tick(link::CyclicCommand{}, true);
        if (r.had_mbx && r.mbx_err == link::FrameError::None && m.mailbox.hasMessage()) {
            CHECK(m.mailbox.messageId() == link::msg::kCountersResponse);
            link::Counters c;
            REQUIRE(link::decodeCounters(m.mailbox.message(), m.mailbox.messageBytes(), c));
            CHECK(c.cyclic_crc_errors == 1);
            m.mailbox.release();
            got_cnt = true;
        }
    }
    CHECK(got_cnt);
    for (int i = 0; i < 4; ++i) {
        (void)m.tick(link::CyclicCommand{}, m.mailbox.wantsExchange());
    }

    // 1b. The same after packed exchanges: past its cyclic frame the aux's
    // reply storage holds zeros, not the last (still valid) mailbox frame.
    REQUIRE_FALSE(m.next_packed);
    bus.injectNext({BusFault::Kind::CorruptRequestByte, link::kEmptyCyclicFrameBytes - 1U, 0xFF, BusFault::kAnyNode});
    (void)m.tick(link::CyclicCommand{}, true);
    const auto stale = m.tick(link::CyclicCommand{}, false);
    CHECK(stale.had_mbx);
    CHECK(stale.mbx_err != link::FrameError::None);
    CHECK(slave.stats().unexpected_packed == 2);
    for (int i = 0; i < 4; ++i) {
        (void)m.tick(link::CyclicCommand{}, m.mailbox.wantsExchange());
    }

    // 2. Multi-fragment HELLO under both request and reply corruption:
    const uint32_t aux_errors_before = slave.counters().mailbox_errors;
    const uint32_t master_errors_before = m.mbx_errors;
    REQUIRE(m.mailbox.send(link::msg::kHelloRequest, nullptr, 0));
    bool got_hello = false;
    for (int i = 0; i < 200 && !got_hello; ++i) {
        if (i == 5 || i == 23 || i == 41) {
            // Corrupt mailbox reply byte (last byte of packed transfer).
            bus.injectNext({BusFault::Kind::CorruptReplyByte, BusFault::kLastByte, 0xFF, BusFault::kAnyNode});
        } else if (i == 12 || i == 31) {
            // Corrupt mailbox request byte (last byte of packed request).
            bus.injectNext({BusFault::Kind::CorruptRequestByte, BusFault::kLastByte, 0xFF, BusFault::kAnyNode});
        }
        const auto r = m.tick(link::CyclicCommand{}, true);
        if (r.had_mbx && r.mbx_err == link::FrameError::None && m.mailbox.hasMessage()) {
            CHECK(m.mailbox.messageId() == link::msg::kHelloResponse);
            link::Hello h;
            REQUIRE(link::decodeHello(m.mailbox.message(), m.mailbox.messageBytes(), h));
            CHECK(h.pin_count == link::kMaxPins);
            m.mailbox.release();
            got_hello = true;
        }
    }
    CHECK(got_hello);
    CHECK(slave.counters().mailbox_errors - aux_errors_before == 2U); // requests corrupted at 12 and 31
    CHECK(m.mbx_errors - master_errors_before == 3U);                 // replies corrupted at 5, 23 and 41

    // 3. Lost StartResponse recovers cleanly at L_old before layout switch!
    for (int i = 0; i < 6; ++i) {
        (void)m.tick(link::CyclicCommand{}, m.mailbox.wantsExchange());
    }
    auto cfg = request({motor(1, 2, 20000), encoder(3, 4, 0)}, 1, 30);
    std::array<uint8_t, link::kMaxConfigureBytes> cbuf{};
    size_t n = link::encodeConfigureRequest(cfg, cbuf.data(), cbuf.size());
    uint8_t rid = 0;
    std::vector<uint8_t> body;
    REQUIRE(m.request(link::msg::kConfigureRequest, cbuf.data(), n, rid, body));

    std::array<uint8_t, 8> sbuf{};
    n = link::encodeStartRequest({1}, sbuf.data(), sbuf.size());
    REQUIRE(m.mailbox.send(link::msg::kStartRequest, sbuf.data(), n));
    // Corrupt the reply 2 ticks after START so the first StartResponse is lost;
    // slave stays at L_old and go-back resends StartResponse cleanly!
    bool got_start = false;
    for (int i = 0; i < 40 && !got_start; ++i) {
        if (i == 2) {
            bus.injectNext({BusFault::Kind::CorruptReplyByte, BusFault::kLastByte, 0xFF, BusFault::kAnyNode});
        }
        const auto r = m.tick(link::CyclicCommand{}, true);
        if (r.had_mbx && r.mbx_err == link::FrameError::None && m.mailbox.hasMessage()) {
            CHECK(m.mailbox.messageId() == link::msg::kStartResponse);
            link::StartResponse sr;
            REQUIRE(link::decodeStartResponse(m.mailbox.message(), m.mailbox.messageBytes(), sr));
            CHECK(sr.result == link::StartResult::Ok);
            m.mailbox.release();
            got_start = true;
        }
    }
    CHECK(got_start);
    // Switch at once, as DriveLink does: no mailbox frame is lost on the way.
    const uint32_t aux_errors = slave.counters().mailbox_errors;
    const uint32_t master_errors = m.mbx_errors;
    link::CyclicCommand forced;
    forced.force_mask = 0x0001;
    (void)m.switchLayout(link::layoutOf(cfg), 1, link::CyclicCommand{}, forced);
    for (int i = 0; i < 6; ++i) {
        (void)m.tick(forced, m.mailbox.wantsExchange());
    }
    const auto run_r = m.tick(forced, false);
    REQUIRE(run_r.cyc_err == link::FrameError::None);
    CHECK(run_r.state.epoch == 1);
    CHECK(slave.counters().mailbox_errors == aux_errors);
    CHECK(m.mbx_errors == master_errors);
}

/// START switches from the empty image to a layout whose SPI transfer (52
/// bytes) is longer than the empty packed transfer (48), then shrinks back
/// to one motor, each time switching as soon as START answers: no cyclic or
/// mailbox frame is lost or repeated on either side.
void runEagerSwitchGrowAndShrink(link::Transport transport)
{
    LargeBoardFixture fix(transport);
    FakeHal hal;
    LinkSlave slave(fix.board, makeIdentity(link::McuKind::Esp32s3, 0x6161), hal);
    REQUIRE(slave.init(1000) == BoardError::None);
    FakeBus bus(transport, 1000);
    REQUIRE(bus.attach(slave));
    ConformanceMaster m(bus, slave.nodeId());
    REQUIRE(m.handshakeNewSession());

    // 8 servos, 2 motors, 4 encoders: command 49 bytes, state 45, SPI L = 52.
    const auto big = request({servo(1, 50), servo(2, 50), servo(3, 50), servo(4, 50), servo(5, 50), servo(6, 50),
                              servo(7, 50), servo(8, 50), motor(9, 10, 20000), motor(11, 12, 20000),
                              encoder(13, 14, 0), encoder(15, 16, 0), encoder(17, 18, 0), encoder(19, 20, 0)},
                             1, 30);
    REQUIRE(link::layoutOf(big).commandFrameBytes() == 49U);
    if (transport == link::Transport::Spi) {
        REQUIRE(transferGeometry(transport, link::layoutOf(big)).rx_cyclic_bytes > 48U);
    }
    const link::Counters c0 = slave.counters();
    m.configureAndStart(big);
    CHECK(slave.wireEpoch() == 1);
    CHECK_FALSE(slave.pendingLayoutSwitch());

    link::CyclicCommand disarmed;
    disarmed.force_mask = 0x0300; // motors 8 and 9
    hal.counts[12] = 4242;
    (void)m.tick(disarmed, false);
    const auto r1 = m.tick(disarmed, false);
    REQUIRE(r1.cyc_err == link::FrameError::None);
    CHECK(r1.image == link::Image::Configured);
    CHECK(r1.state.epoch == 1);
    CHECK(r1.state.channels[12].count == 4242);

    // Shrink to one motor, again switching at once.
    const auto small = request({motor(9, 10, 20000)}, 2, 30);
    m.configureAndStart(small, disarmed);
    CHECK(slave.wireEpoch() == 2);
    link::CyclicCommand one;
    one.force_mask = 0x0001;
    (void)m.tick(one, false);
    const auto r2 = m.tick(one, false);
    REQUIRE(r2.cyc_err == link::FrameError::None);
    CHECK(r2.state.epoch == 2);

    const link::Counters c = slave.counters();
    CHECK(c.cyclic_crc_errors == c0.cyclic_crc_errors);
    CHECK(c.cyclic_header_errors == c0.cyclic_header_errors);
    CHECK(c.cyclic_epoch_mismatches == 0U);
    CHECK(c.mailbox_errors == 0U);
    CHECK(c.mailbox_duplicates == 0U);
    CHECK(slave.stats().unexpected_packed == 0U);
    CHECK(slave.stats().mailbox_out_of_order == 0U);
    CHECK(m.mbx_errors == 0U);
    CHECK(m.mailbox.counters().duplicates == 0U);
    CHECK(m.mailbox.counters().out_of_order == 0U);
}

} // namespace

// ---- Transport-agnostic conformance cases (both SPI and I2C) ---------------

TEST_CASE("Conformance (SPI and I2C): full bring-up, 48-pin HELLO and cyclic I/O")
{
    SUBCASE("SPI") { runFullBringupAndIo(link::Transport::Spi); }
    SUBCASE("I2C") { runFullBringupAndIo(link::Transport::I2c); }
}

TEST_CASE("Conformance (SPI and I2C): reconfiguration growing/shrinking and mid-reconfig reboot")
{
    SUBCASE("SPI") { runReconfigGrowingShrinkingAndReboot(link::Transport::Spi); }
    SUBCASE("I2C") { runReconfigGrowingShrinkingAndReboot(link::Transport::I2c); }
}

TEST_CASE("Conformance (SPI and I2C): START switches at once, growing past the empty packed transfer and "
          "shrinking, without loss")
{
    SUBCASE("SPI") { runEagerSwitchGrowAndShrink(link::Transport::Spi); }
    SUBCASE("I2C") { runEagerSwitchGrowAndShrink(link::Transport::I2c); }
}

TEST_CASE("Conformance (SPI and I2C): watchdog trip on request cut, latch hold and u16 wrap release")
{
    SUBCASE("SPI") { runWatchdogLatchAndRequestCut(link::Transport::Spi); }
    SUBCASE("I2C") { runWatchdogLatchAndRequestCut(link::Transport::I2c); }
}

TEST_CASE("Conformance (SPI and I2C): mailbox recovery under loss and unexpected packed transfer")
{
    SUBCASE("SPI") { runMailboxUnderLossAndUnexpectedPacked(link::Transport::Spi); }
    SUBCASE("I2C") { runMailboxUnderLossAndUnexpectedPacked(link::Transport::I2c); }
}

// ---- Bus-specific conformance cases ----------------------------------------

TEST_CASE("Conformance (I2C): partial read resets reply to byte 0, NACK and stuck bus")
{
    Board b = espBoard();
    FakeHal hal;
    hal.straps = 0b01; // 0x21
    LinkSlave slave(b, makeIdentity(link::McuKind::Esp32s3, 0x2100), hal);
    REQUIRE(slave.init(1000) == BoardError::None);

    FakeBus bus(link::Transport::I2c, 1000);
    REQUIRE(bus.attach(slave));
    ConformanceMaster m(bus, slave.nodeId());
    REQUIRE(m.handshakeNewSession());

    auto cfg = request({servo(1, 50), servo(2, 50)}, 1, 20);
    m.configureAndStart(cfg);
    (void)m.tick(link::CyclicCommand{}, false);

    // Partial read of only 3 bytes: master fails Short, but slave resets its
    // next reply to byte 0 so the very next transfer decodes cleanly!
    bus.injectNext({BusFault::Kind::PartialRead, 3, 0, slave.nodeId()});
    const auto r_part = m.tick(link::CyclicCommand{}, false);
    CHECK(r_part.bus_status == BusStatus::Ok);
    CHECK(r_part.cyc_err == link::FrameError::Short);

    const auto r_next = m.tick(link::CyclicCommand{}, false);
    CHECK(r_next.bus_status == BusStatus::Ok);
    CHECK(r_next.cyc_err == link::FrameError::None);
    CHECK(r_next.state.epoch == 1);

    // NACK on unknown address leaves our slave untouched.
    const uint32_t good_before = slave.counters().cyclic_good;
    const std::array<uint8_t, 13> dummy{};
    const auto nack_res = bus.transfer(0x55, dummy, 13);
    CHECK(nack_res.status == BusStatus::Nack);
    CHECK(slave.counters().cyclic_good == good_before);

    // Stuck bus blocks transfers; if held past 20 ms timeout, slave trips its
    // watchdog independently while the bus is stuck!
    bus.setPersistentFault({BusFault::Kind::StuckBus, 0, 0, BusFault::kAnyNode});
    const auto stuck_res = m.tick(link::CyclicCommand{}, false);
    CHECK(stuck_res.bus_status == BusStatus::BusStuck);
    bus.advanceAndPoll(25000, 1000);
    CHECK(slave.channels().watchdogTripped());

    // Bus recovers: first reply carries kWatchdogTripped!
    bus.clearPersistentFault();
    const auto rec = m.tick(link::CyclicCommand{}, false);
    REQUIRE(rec.bus_status == BusStatus::Ok);
    REQUIRE(rec.cyc_err == link::FrameError::None);
    CHECK((rec.state.status & link::status_flag::kWatchdogTripped) != 0U);
}

TEST_CASE("Conformance (I2C): two aux slaves share one I2C bus without interference")
{
    Board b = espBoard();
    FakeHal hal_a;
    hal_a.straps = 0b00; // 0x20
    FakeHal hal_b;
    hal_b.straps = 0b01; // 0x21

    LinkSlave slave_a(b, makeIdentity(link::McuKind::Esp32s3, 0xAAAA), hal_a);
    LinkSlave slave_b(b, makeIdentity(link::McuKind::Esp32s3, 0xBBBB), hal_b);
    REQUIRE(slave_a.init(1000) == BoardError::None);
    REQUIRE(slave_b.init(1000) == BoardError::None);
    REQUIRE(slave_a.nodeId() == 0x20);
    REQUIRE(slave_b.nodeId() == 0x21);

    FakeBus bus(link::Transport::I2c, 1000);
    bus.setProcDelayUs(80);
    REQUIRE(bus.attach(slave_a));
    REQUIRE(bus.attach(slave_b));

    ConformanceMaster ma(bus, slave_a.nodeId());
    ConformanceMaster mb(bus, slave_b.nodeId());
    REQUIRE(ma.handshakeNewSession());
    REQUIRE(mb.handshakeNewSession());

    // Configure different layouts on A (2 servos) and B (1 encoder + 1 servo).
    ma.configureAndStart(request({servo(1, 50), servo(2, 50)}, 1, 50));
    mb.configureAndStart(request({encoder(1, 2, 0), servo(3, 50)}, 1, 50));
    hal_b.counts[0] = 9001;
    (void)ma.tick(link::CyclicCommand{}, false);
    (void)mb.tick(link::CyclicCommand{}, false);

    // Faults on A (partial read + corrupted request) do not disturb B!
    bus.injectNext({BusFault::Kind::PartialRead, 4, 0, slave_a.nodeId()});
    bus.injectNext({BusFault::Kind::CorruptRequestByte, BusFault::kLastByte, 0xFF, slave_a.nodeId()});

    const auto ra1 = ma.tick(link::CyclicCommand{}, false);
    CHECK(ra1.cyc_err == link::FrameError::Short);
    const auto rb1 = mb.tick(link::CyclicCommand{}, false);
    REQUIRE(rb1.cyc_err == link::FrameError::None);
    CHECK(rb1.state.session_id == 0xBBBB);
    CHECK(rb1.state.channels[0].count == 9001);
    CHECK(rb1.state.channels[0].sample_offset_us == 80);

    // Second tick: A had request corrupted, B stays completely clean.
    (void)ma.tick(link::CyclicCommand{}, false);
    const auto rb2 = mb.tick(link::CyclicCommand{}, false);
    REQUIRE(rb2.cyc_err == link::FrameError::None);
    CHECK(slave_b.counters().cyclic_crc_errors == 0);
    CHECK(slave_b.counters().cyclic_header_errors == 0);
    CHECK(slave_a.counters().cyclic_crc_errors == 1);

    // A recovers immediately on the next good tick.
    const auto ra3 = ma.tick(link::CyclicCommand{}, false);
    REQUIRE(ra3.cyc_err == link::FrameError::None);
    CHECK(ra3.state.session_id == 0xAAAA);
    CHECK(ra3.state.epoch == 1);
}

TEST_CASE("Conformance (SPI): CS-slot isolation and unattached CS zeros")
{
    Board b0 = stmBoard();
    b0.node_id_base = 0;
    Board b1 = stmBoard();
    b1.node_id_base = 1;

    FakeHal hal0;
    FakeHal hal1;
    LinkSlave s0(b0, makeIdentity(link::McuKind::Stm32f411, 0x0010), hal0);
    LinkSlave s1(b1, makeIdentity(link::McuKind::Stm32f411, 0x0011), hal1);
    REQUIRE(s0.init(1000) == BoardError::None);
    REQUIRE(s1.init(1000) == BoardError::None);

    FakeBus bus(link::Transport::Spi, 1000);
    REQUIRE(bus.attach(s0));
    REQUIRE(bus.attach(s1));

    // Unattached CS slot 2 clocks all zeros (fails CRC on master) without
    // touching s0 or s1.
    const std::array<uint8_t, 16> tx{};
    const auto r_unattached = bus.transfer(2, tx, 16);
    CHECK(r_unattached.status == BusStatus::Ok);
    REQUIRE(r_unattached.rx.size() == 16);
    for (uint8_t byte : r_unattached.rx) {
        CHECK(byte == 0);
    }
    CHECK(s0.counters().cyclic_good == 0);
    CHECK(s1.counters().cyclic_good == 0);

    // Both CS slots bring up cleanly on the shared bus.
    ConformanceMaster m0(bus, 0);
    ConformanceMaster m1(bus, 1);
    REQUIRE(m0.handshakeNewSession());
    REQUIRE(m1.handshakeNewSession());
    const auto r0 = m0.tick(link::CyclicCommand{}, false);
    const auto r1 = m1.tick(link::CyclicCommand{}, false);
    REQUIRE(r0.cyc_err == link::FrameError::None);
    REQUIRE(r1.cyc_err == link::FrameError::None);
    CHECK(r0.state.session_id == 0x0010);
    CHECK(r1.state.session_id == 0x0011);
}
