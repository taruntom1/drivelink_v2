#include <doctest.h>

#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "drivelink/aux_common/link_slave.hpp"
#include "aux_test/fake_hal.hpp"
#include "aux_test/test_boards.hpp"

using namespace drivelink::aux_common;
using namespace aux_test;
namespace link = drivelink::protocol::aux_link;

namespace {

SlaveIdentity testIdentity(link::McuKind mcu = link::McuKind::Stm32f411, uint16_t session_id = 0x1234)
{
    SlaveIdentity id;
    id.fw_major = 0;
    id.fw_minor = 3;
    id.fw_patch = 1;
    id.build_id = 0xCAFEBABE;
    id.mcu = mcu;
    id.unique_id_len = 4;
    id.unique_id = {0x11, 0x22, 0x33, 0x44};
    id.session_id = session_id;
    return id;
}

/// Minimal master helper for unit-testing LinkSlave directly over onTransfer.
struct DirectMaster {
    LinkSlave &slave;
    link::Transport transport;
    uint8_t node_id;
    link::Layout layout;
    uint16_t epoch = 0;
    uint8_t cyc_seq = 0;
    uint8_t mbx_seq = 0;
    link::MailboxEndpoint mailbox;
    bool next_packed = false;
    bool run_control_timer = false;
    TimeUs clock = 1000;

    DirectMaster(LinkSlave &s)
        : slave(s), transport(s.board().transport), node_id(s.nodeId())
    {
    }

    struct ExchangeResult {
        link::FrameHeader cyc_header;
        link::CyclicState state;
        link::Image image = link::Image::Configured;
        link::FrameError cyc_err = link::FrameError::None;
        bool had_mbx = false;
        link::FrameHeader mbx_header;
        link::Fragment mbx_frag;
        link::FrameError mbx_err = link::FrameError::None;
    };

    ExchangeResult exchange(const link::CyclicCommand &cmd_in, bool announce_mbx, uint32_t step_us = 1000,
                            uint32_t proc_delay_us = 50, bool have_start = true)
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
        const size_t tx_len = packRequest(transport, layout, {cyc_buf.data(), cyc_len}, mbx_span, tx_buf.data(),
                                          tx_buf.size());
        REQUIRE(tx_len > 0U);

        // Capture slave's prepared reply BEFORE delivering our request (replies
        // are prepared ahead of the exchange).
        const PreparedReply prep = slave.preparedReply();
        std::vector<uint8_t> rx_copy(prep.tx.begin(), prep.tx.end());

        // Deliver request (simulating SPI RX capacity cap).
        const size_t delivered = tx_len <= prep.rx_capacity ? tx_len : prep.rx_capacity;
        const TimeUs start = clock;
        clock += proc_delay_us;
        slave.onTransfer({tx_buf.data(), delivered}, start, have_start, clock);
        clock = start + step_us;
        if (run_control_timer) {
            (void)slave.poll(clock);
        }

        next_packed = announce_mbx;

        ExchangeResult res;
        res.cyc_err =
            link::decodeReply(layout, node_id, rx_copy.data(), rx_copy.size(), res.cyc_header, res.state, res.image);
        if (packed) {
            res.had_mbx = true;
            const TransferGeometry g = transferGeometry(transport, layout);
            if (rx_copy.size() >= g.txBytes(true)) {
                res.mbx_err = link::decodeMailbox(rx_copy.data() + g.tx_mailbox_offset, link::kMailboxFrameBytes,
                                                  link::Kind::MailboxReply, node_id, res.mbx_header, res.mbx_frag);
                if (res.mbx_err == link::FrameError::None) {
                    mailbox.incoming(res.mbx_frag);
                }
            } else {
                res.mbx_err = link::FrameError::Short;
            }
        }
        return res;
    }

    /// Send one mailbox request and pump exchanges until the response arrives
    /// (and the final ACK is delivered).
    bool roundTrip(uint8_t req_id, const uint8_t *body, size_t len, uint8_t &resp_id, std::vector<uint8_t> &resp_body,
                   int max_ticks = 120, const link::CyclicCommand &base = link::CyclicCommand{})
    {
        REQUIRE(mailbox.send(req_id, body, len));
        bool got = false;
        for (int i = 0; i < max_ticks; ++i) {
            const bool want = mailbox.wantsExchange() || !got;
            const auto res = exchange(base, want);
            if (res.had_mbx && res.mbx_err == link::FrameError::None && mailbox.hasMessage()) {
                resp_id = mailbox.messageId();
                resp_body.assign(mailbox.message(), mailbox.message() + mailbox.messageBytes());
                mailbox.release();
                got = true;
            }
            if (got && !mailbox.wantsExchange() && !next_packed &&
                (res.cyc_err == link::FrameError::None &&
                 (res.state.status & link::status_flag::kMailboxPending) == 0U)) {
                return true;
            }
        }
        return got;
    }
};

} // namespace

TEST_CASE("LinkSlave accepts only staged closed-loop starts and deduplicates applied operations")
{
    for (const link::Transport transport : {link::Transport::Spi, link::Transport::I2c}) {
        CAPTURE(static_cast<uint8_t>(transport));
        const bool spi = transport == link::Transport::Spi;
        const Board board = spi ? stmBoard() : espBoard();
        const auto channel = spi ? closedLoop(0x08, 0x10, 0x00, 0x01, 1000, link::Telemetry::Full, 1, 2)
                                 : closedLoop(1, 2, 3, 4, 1000, link::Telemetry::Full);
        FakeHal hal;
        LinkSlave slave(board, testIdentity(), hal);
        REQUIRE(slave.init(0) == BoardError::None);
        DirectMaster master(slave);
        master.run_control_timer = true;
        std::array<uint8_t, link::kMaxConfigureBytes> bytes{};
        uint8_t response = 0;
        std::vector<uint8_t> body;
        const auto cfg = request({channel});
        auto n = link::encodeConfigureRequest(cfg, bytes.data(), bytes.size());
        REQUIRE(master.roundTrip(link::msg::kConfigureRequest, bytes.data(), n, response, body));
        REQUIRE(response == link::msg::kConfigureResponse);
        link::ConfigureResponse configured;
        REQUIRE(link::decodeConfigureResponse(body.data(), body.size(), configured));
        REQUIRE(configured.accepted());

        n = link::encodeStartRequest({cfg.epoch}, bytes.data(), bytes.size());
        REQUIRE(master.roundTrip(link::msg::kStartRequest, bytes.data(), n, response, body));
        CHECK(response == link::msg::kRejected);
        CHECK(slave.activeEpoch() == 0U);

        auto params = closedLoopParams(cfg.epoch);
        params.vel.kp = 0.0F;
        params.vel.ki = 1.0F;
        for (float gain : {1.0F, 0.0F}) {
            params.vel.ki = gain; // even a conflicting retry must keep the original snapshot
            n = link::encodeClosedLoopParams(params, bytes.data(), bytes.size());
            REQUIRE(master.roundTrip(link::msg::kSetClosedLoopParamsRequest, bytes.data(), n, response, body));
            CHECK(response == link::msg::kSetClosedLoopParamsResponse);
        }
        n = link::encodeStartRequest({cfg.epoch}, bytes.data(), bytes.size());
        REQUIRE(master.roundTrip(link::msg::kStartRequest, bytes.data(), n, response, body));
        REQUIRE(response == link::msg::kStartResponse);
        master.layout = link::layoutOf(cfg);
        master.epoch = cfg.epoch;
        link::CyclicCommand cmd;
        cmd.force_mask = 1;
        (void)master.exchange(cmd, false);
        cmd.arm_gen = 1;
        cmd.channels[0].closed_loop.mode = link::ControlMode::Velocity;
        (void)master.exchange(cmd, false);
        cmd.force_mask = 0;
        cmd.channels[0].closed_loop = {link::ControlMode::Velocity, 1.0F, 1};
        auto integrator = [&] {
            const auto state = master.exchange(cmd, false);
            REQUIRE(state.cyc_err == link::FrameError::None);
            return state.state.channels[0].closed_loop.vel.integrator;
        };
        for (int i = 0; i < 60; ++i) {
            (void)integrator();
        }
        CHECK(integrator() > 0.05F);

        const link::ClosedLoopAddress reset{cfg.epoch, 0, 101};
        n = link::encodeClosedLoopAddress(reset, bytes.data(), bytes.size());
        REQUIRE(master.roundTrip(link::msg::kResetIntegratorsRequest, bytes.data(), n, response, body, 120, cmd));
        CHECK(response == link::msg::kResetIntegratorsResponse);
        link::ClosedLoopAddress acknowledged;
        REQUIRE(link::decodeClosedLoopAddress(body.data(), body.size(), acknowledged));
        CHECK(acknowledged == reset);
        CHECK(integrator() < 0.02F);
        for (int i = 0; i < 60; ++i) {
            (void)integrator();
        }
        const float before_retry = integrator();
        REQUIRE(master.roundTrip(link::msg::kResetIntegratorsRequest, bytes.data(), n, response, body, 120, cmd));
        CHECK(response == link::msg::kResetIntegratorsResponse);
        CHECK(integrator() > before_retry);
    }
}

TEST_CASE("LinkSlave init validates board, applies straps and builds empty reply")
{
    FakeHal hal;
    Board bad = stmBoard();
    bad.max_channels = 0;
    LinkSlave bad_slave(bad, testIdentity(), hal);
    CHECK(bad_slave.init(0) == BoardError::MaxChannels);
    CHECK_FALSE(bad_slave.ready());
    CHECK(bad_slave.preparedReply().tx.empty());

    // ESP32 I2C board with two straps: base 0x20 + straps 0b11 = 0x23.
    hal.straps = 0b11;
    Board esp = espBoard();
    LinkSlave slave(esp, testIdentity(link::McuKind::Esp32s3, 0xABCD), hal);
    REQUIRE(slave.init(100) == BoardError::None);
    CHECK(slave.ready());
    CHECK(slave.nodeId() == 0x23);
    CHECK(slave.activeEpoch() == 0);

    const PreparedReply prep = slave.preparedReply();
    CHECK_FALSE(prep.packed);
    CHECK(prep.tx.size() == link::kEmptyCyclicFrameBytes); // I2C: 13 bytes
    CHECK(prep.rx_capacity == link::kEmptyCyclicFrameBytes + link::kMailboxFrameBytes);

    link::FrameHeader h;
    link::CyclicState st;
    CHECK(link::decodeState(link::Layout{}, 0x23, prep.tx.data(), prep.tx.size(), h, st) == link::FrameError::None);
    CHECK(h.seq == 0);
    CHECK(st.session_id == 0xABCD);
    CHECK(st.epoch == 0);
    CHECK(st.status == link::status_flag::kUnconfigured);
    CHECK(st.fault_mask == 0);
}

TEST_CASE("LinkSlave SEQ rule, bad frames and kNewSession reset")
{
    FakeHal hal;
    LinkSlave slave(stmBoard(), testIdentity(), hal);
    REQUIRE(slave.init(0) == BoardError::None);

    // Send good empty command seq 7.
    std::array<uint8_t, kMaxTransferBytes> buf{};
    link::CyclicCommand cmd;
    const size_t n = link::encodeCommand(link::Layout{}, slave.nodeId(), 7, cmd, buf.data(), buf.size());
    REQUIRE(n == 13);
    slave.onTransfer({buf.data(), 16}, 100, true, 120);

    auto readSeq = [&]() {
        link::FrameHeader h;
        link::CyclicState st;
        const auto p = slave.preparedReply();
        REQUIRE(link::decodeState(link::Layout{}, slave.nodeId(), p.tx.data(), p.tx.size(), h, st) ==
                link::FrameError::None);
        return h.seq;
    };
    CHECK(readSeq() == 7);
    CHECK(slave.counters().cyclic_good == 1);

    // Corrupt CRC: SEQ stays 7, cyclic_crc_errors increments.
    buf[n - 1] ^= 0xFF;
    slave.onTransfer({buf.data(), 16}, 200, true, 220);
    CHECK(readSeq() == 7);
    CHECK(slave.counters().cyclic_crc_errors == 1);

    // Wrong node_id: SEQ stays 7, cyclic_header_errors increments.
    (void)link::encodeCommand(link::Layout{}, static_cast<uint8_t>(slave.nodeId() + 1U), 9, cmd, buf.data(), buf.size());
    slave.onTransfer({buf.data(), 16}, 300, true, 320);
    CHECK(readSeq() == 7);
    CHECK(slave.counters().cyclic_header_errors == 1);

    // Short frame: cyclic_header_errors increments.
    slave.onTransfer({buf.data(), 5}, 400, true, 420);
    CHECK(readSeq() == 7);
    CHECK(slave.counters().cyclic_header_errors == 2);

    // kNewSession clears mailbox stream and echoes SEQ.
    DirectMaster m(slave);
    uint8_t resp_id = 0;
    std::vector<uint8_t> resp_body;
    REQUIRE(m.roundTrip(link::msg::kCountersRequest, nullptr, 0, resp_id, resp_body));
    CHECK(resp_id == link::msg::kCountersResponse);

    // Send a kNewSession flagged command, then verify a fresh HELLO succeeds
    // even after resetting master's mailbox endpoint too.
    link::CyclicCommand ns_cmd;
    ns_cmd.flags = link::command_flag::kNewSession;
    (void)m.exchange(ns_cmd, false);
    const auto after_ns = m.exchange(link::CyclicCommand{}, false);
    CHECK(after_ns.cyc_err == link::FrameError::None);
    CHECK(after_ns.cyc_header.seq == static_cast<uint8_t>(m.cyc_seq - 1U));
    m.mailbox.reset();

    REQUIRE(m.roundTrip(link::msg::kHelloRequest, nullptr, 0, resp_id, resp_body));
    CHECK(resp_id == link::msg::kHelloResponse);
}

TEST_CASE("LinkSlave session: HELLO, CONFIGURE, START, deferred switch, COUNTERS, REJECTED, UNSUPPORTED")
{
    FakeHal hal;
    LinkSlave slave(stmBoard(), testIdentity(link::McuKind::Stm32f411, 0x55AA), hal);
    REQUIRE(slave.init(100) == BoardError::None);
    DirectMaster m(slave);

    // 1. HELLO.
    uint8_t resp_id = 0;
    std::vector<uint8_t> body;
    REQUIRE(m.roundTrip(link::msg::kHelloRequest, nullptr, 0, resp_id, body));
    CHECK(resp_id == link::msg::kHelloResponse);
    link::Hello hello;
    REQUIRE(link::decodeHello(body.data(), body.size(), hello));
    CHECK(hello.link_version == link::kVersion);
    CHECK(hello.fw_minor == 3);
    CHECK(hello.build_id == 0xCAFEBABE);
    CHECK(hello.mcu == link::McuKind::Stm32f411);
    CHECK(hello.transport == link::Transport::Spi);
    CHECK(hello.program == link::Program::App);
    CHECK(hello.max_channels == 8);
    CHECK(hello.board_id == static_cast<uint16_t>(stmBoard().hardware->id));
    CHECK(hello.hwcaps_hash == stmBoard().hardware->hash);

    // 2. Malformed HELLO (non-empty body) -> REJECTED(Malformed).
    const uint8_t junk = 0x99;
    REQUIRE(m.roundTrip(link::msg::kHelloRequest, &junk, 1, resp_id, body));
    CHECK(resp_id == link::msg::kRejected);
    link::Rejected rej;
    REQUIRE(link::decodeRejected(body.data(), body.size(), rej));
    CHECK(rej.request_id == link::msg::kHelloRequest);
    CHECK(rej.reason == link::RejectReason::Malformed);

    // 3. Unknown request id -> UNSUPPORTED.
    REQUIRE(m.roundTrip(0x42, nullptr, 0, resp_id, body));
    CHECK(resp_id == link::msg::kUnsupported);
    uint8_t unsup_id = 0;
    REQUIRE(link::decodeUnsupported(body.data(), body.size(), unsup_id));
    CHECK(unsup_id == 0x42);

    // 4. START before CONFIGURE -> NotConfigured.
    std::array<uint8_t, 16> req_buf{};
    size_t req_len = link::encodeStartRequest({1}, req_buf.data(), req_buf.size());
    REQUIRE(m.roundTrip(link::msg::kStartRequest, req_buf.data(), req_len, resp_id, body));
    CHECK(resp_id == link::msg::kStartResponse);
    link::StartResponse sr;
    REQUIRE(link::decodeStartResponse(body.data(), body.size(), sr));
    CHECK(sr.epoch == 1);
    CHECK(sr.result == link::StartResult::NotConfigured);

    // 5. CONFIGURE with invalid timeout_ms (0 and 1001) -> REJECTED(Malformed).
    auto cfg_bad_tmo = request({motor(0x08, 0x10, 20000, 1)}, 1, 0);
    std::array<uint8_t, link::kMaxConfigureBytes> cfg_buf{};
    req_len = link::encodeConfigureRequest(cfg_bad_tmo, cfg_buf.data(), cfg_buf.size());
    REQUIRE(m.roundTrip(link::msg::kConfigureRequest, cfg_buf.data(), req_len, resp_id, body));
    CHECK(resp_id == link::msg::kRejected);
    REQUIRE(link::decodeRejected(body.data(), body.size(), rej));
    CHECK(rej.reason == link::RejectReason::Malformed);

    cfg_bad_tmo.timeout_ms = 1001;
    req_len = link::encodeConfigureRequest(cfg_bad_tmo, cfg_buf.data(), cfg_buf.size());
    REQUIRE(m.roundTrip(link::msg::kConfigureRequest, cfg_buf.data(), req_len, resp_id, body));
    CHECK(resp_id == link::msg::kRejected);

    // 6. CONFIGURE with channel error (unsafe pin) -> ConfigureResponse not accepted.
    auto cfg_bad_pin = request({motor(0x0F, 0x10, 20000)}, 1, 20);
    req_len = link::encodeConfigureRequest(cfg_bad_pin, cfg_buf.data(), cfg_buf.size());
    REQUIRE(m.roundTrip(link::msg::kConfigureRequest, cfg_buf.data(), req_len, resp_id, body));
    CHECK(resp_id == link::msg::kConfigureResponse);
    link::ConfigureResponse cr;
    REQUIRE(link::decodeConfigureResponse(body.data(), body.size(), cr));
    CHECK_FALSE(cr.accepted());
    CHECK(cr.results[0] == link::ConfigResult::UnsafePin);

    // 7. Valid CONFIGURE (motor ch 0 + encoder ch 1) -> accepted.
    auto cfg = request({motor(0x08, 0x10, 20000, 1), encoder(0x00, 0x01, 200, 2)}, 1, 20);
    req_len = link::encodeConfigureRequest(cfg, cfg_buf.data(), cfg_buf.size());
    REQUIRE(m.roundTrip(link::msg::kConfigureRequest, cfg_buf.data(), req_len, resp_id, body));
    CHECK(resp_id == link::msg::kConfigureResponse);
    REQUIRE(link::decodeConfigureResponse(body.data(), body.size(), cr));
    CHECK(cr.accepted());
    CHECK(slave.activeEpoch() == 0); // not active until START

    // 8. START with wrong epoch -> EpochMismatch.
    req_len = link::encodeStartRequest({2}, req_buf.data(), req_buf.size());
    REQUIRE(m.roundTrip(link::msg::kStartRequest, req_buf.data(), req_len, resp_id, body));
    REQUIRE(link::decodeStartResponse(body.data(), body.size(), sr));
    CHECK(sr.result == link::StartResult::EpochMismatch);

    // 9. START with epoch 1 -> Ok; slave keeps empty wire layout until cmd(L_new)!
    req_len = link::encodeStartRequest({1}, req_buf.data(), req_buf.size());
    REQUIRE(m.roundTrip(link::msg::kStartRequest, req_buf.data(), req_len, resp_id, body));
    REQUIRE(link::decodeStartResponse(body.data(), body.size(), sr));
    CHECK(sr.epoch == 1);
    CHECK(sr.result == link::StartResult::Ok);
    CHECK(slave.activeEpoch() == 1);
    CHECK(slave.pendingLayoutSwitch());
    CHECK(slave.wireEpoch() == 0);
    CHECK(slave.preparedReply().rx_capacity ==
          transferGeometry(link::Transport::Spi, link::layoutOf(cfg)).rxBytes(true));

    // Retried START(1) while still pending switch is idempotent Ok!
    REQUIRE(m.roundTrip(link::msg::kStartRequest, req_buf.data(), req_len, resp_id, body));
    REQUIRE(link::decodeStartResponse(body.data(), body.size(), sr));
    CHECK(sr.result == link::StartResult::Ok);

    // Now DriveLink switches to L_new, epoch 1.
    m.layout = link::layoutOf(cfg);
    m.epoch = 1;
    hal.counts[1] = 12345;
    link::CyclicCommand run_cmd;
    run_cmd.arm_gen = 1;
    run_cmd.force_mask = 0x0001; // motor forced (disarmed)
    // First exchange with L_new: slave's reply in-flight was still Empty,
    // while our cmd(L_new) commits the slave's wire switch!
    const auto sw = m.exchange(run_cmd, false, 1000, 75);
    CHECK(sw.cyc_err == link::FrameError::None);
    CHECK(sw.image == link::Image::Empty);
    CHECK_FALSE(slave.pendingLayoutSwitch());
    CHECK(slave.wireEpoch() == 1);

    // Second exchange with L_new: slave replies with L_new, encoder count and
    // sample_offset_us == proc_delay_us (75 µs)!
    const auto r1 = m.exchange(run_cmd, false, 1000, 40);
    CHECK(r1.cyc_err == link::FrameError::None);
    CHECK(r1.image == link::Image::Configured);
    CHECK(r1.state.epoch == 1);
    CHECK(r1.state.status == 0);
    CHECK(r1.state.channels[1].count == 12345);
    CHECK(r1.state.channels[1].sample_offset_us == 75);

    // Wrong epoch (nonzero) increments cyclic_epoch_mismatches (not cyclic_good)
    // and does NOT drive motor even if force_mask == 0.
    const uint32_t good_before = slave.counters().cyclic_good;
    m.epoch = 99;
    link::CyclicCommand bad_ep;
    bad_ep.arm_gen = 1;
    bad_ep.force_mask = 0;
    bad_ep.channels[0].duty = 10000;
    (void)m.exchange(bad_ep, false);
    CHECK(slave.counters().cyclic_good == good_before);
    CHECK(slave.counters().cyclic_epoch_mismatches == 1);
    CHECK_FALSE(slave.channels().anyMotorReleased());
    m.epoch = 1;

    // Release motor (force_mask = 0) -> CONFIGURE and START refused with WrongState!
    run_cmd.force_mask = 0;
    run_cmd.channels[0].duty = 8000;
    (void)m.exchange(run_cmd, false);
    CHECK(slave.channels().anyMotorReleased());

    // Keep motor released while sending CONFIGURE and START via mailbox.
    auto cfg2 = request({motor(0x08, 0x10, 20000, 1)}, 2, 20);
    req_len = link::encodeConfigureRequest(cfg2, cfg_buf.data(), cfg_buf.size());
    REQUIRE(m.mailbox.send(link::msg::kConfigureRequest, cfg_buf.data(), req_len));
    bool got_rej = false;
    for (int i = 0; i < 40 && !got_rej; ++i) {
        const auto res = m.exchange(run_cmd, true);
        if (res.had_mbx && res.mbx_err == link::FrameError::None && m.mailbox.hasMessage()) {
            CHECK(m.mailbox.messageId() == link::msg::kRejected);
            REQUIRE(link::decodeRejected(m.mailbox.message(), m.mailbox.messageBytes(), rej));
            CHECK(rej.request_id == link::msg::kConfigureRequest);
            CHECK(rej.reason == link::RejectReason::WrongState);
            m.mailbox.release();
            got_rej = true;
        }
    }
    CHECK(got_rej);

    // Flush ACK and also check START is refused with WrongState.
    for (int i = 0; i < 4; ++i) {
        (void)m.exchange(run_cmd, m.mailbox.wantsExchange());
    }
    req_len = link::encodeStartRequest({2}, req_buf.data(), req_buf.size());
    REQUIRE(m.mailbox.send(link::msg::kStartRequest, req_buf.data(), req_len));
    got_rej = false;
    for (int i = 0; i < 40 && !got_rej; ++i) {
        const auto res = m.exchange(run_cmd, true);
        if (res.had_mbx && res.mbx_err == link::FrameError::None && m.mailbox.hasMessage()) {
            CHECK(m.mailbox.messageId() == link::msg::kRejected);
            REQUIRE(link::decodeRejected(m.mailbox.message(), m.mailbox.messageBytes(), rej));
            CHECK(rej.request_id == link::msg::kStartRequest);
            CHECK(rej.reason == link::RejectReason::WrongState);
            m.mailbox.release();
            got_rej = true;
        }
    }
    CHECK(got_rej);

    // COUNTERS request succeeds even while motor runs.
    for (int i = 0; i < 4; ++i) {
        (void)m.exchange(run_cmd, m.mailbox.wantsExchange());
    }
    REQUIRE(m.mailbox.send(link::msg::kCountersRequest, nullptr, 0));
    bool got_cnt = false;
    for (int i = 0; i < 40 && !got_cnt; ++i) {
        const auto res = m.exchange(run_cmd, true);
        if (res.had_mbx && res.mbx_err == link::FrameError::None && m.mailbox.hasMessage()) {
            CHECK(m.mailbox.messageId() == link::msg::kCountersResponse);
            link::Counters wire_c;
            REQUIRE(link::decodeCounters(m.mailbox.message(), m.mailbox.messageBytes(), wire_c));
            CHECK(wire_c.cyclic_good > 0);
            CHECK(wire_c.cyclic_epoch_mismatches == 1);
            CHECK(wire_c.mailbox_good > 0);
            CHECK(wire_c.mailbox_errors == 0);
            m.mailbox.release();
            got_cnt = true;
        }
    }
    CHECK(got_cnt);
}

TEST_CASE("LinkSlave empty-image one-time transition drops config and clears watchdog latch")
{
    FakeHal hal;
    LinkSlave slave(stmBoard(), testIdentity(), hal);
    REQUIRE(slave.init(0) == BoardError::None);
    DirectMaster m(slave);

    auto cfg = request({motor(0x08, 0x10, 20000, 1)}, 1, 20);
    std::array<uint8_t, link::kMaxConfigureBytes> cfg_buf{};
    size_t n = link::encodeConfigureRequest(cfg, cfg_buf.data(), cfg_buf.size());
    uint8_t resp_id = 0;
    std::vector<uint8_t> body;
    REQUIRE(m.roundTrip(link::msg::kConfigureRequest, cfg_buf.data(), n, resp_id, body));
    std::array<uint8_t, 8> start_buf{};
    n = link::encodeStartRequest({1}, start_buf.data(), start_buf.size());
    REQUIRE(m.roundTrip(link::msg::kStartRequest, start_buf.data(), n, resp_id, body));

    // Empty commands BEFORE the first active-epoch command do NOT drop config.
    (void)m.exchange(link::CyclicCommand{}, false);
    CHECK(slave.activeEpoch() == 1);
    CHECK(slave.channels().configured());

    // Switch to active epoch and release motor.
    m.layout = link::layoutOf(cfg);
    m.epoch = 1;
    link::CyclicCommand cmd;
    cmd.arm_gen = 5;
    cmd.force_mask = 0;
    cmd.channels[0].duty = 10000;
    (void)m.exchange(cmd, false);
    CHECK(slave.channels().anyMotorReleased());

    // Advance time past 20 ms timeout via poll() -> watchdog trips and updates prepared reply!
    CHECK_FALSE(slave.poll(m.clock + 10000));
    CHECK(slave.poll(m.clock + 25000));
    CHECK_FALSE(slave.poll(m.clock + 30000)); // true only on the trip poll
    CHECK(slave.channels().watchdogTripped());
    CHECK_FALSE(slave.channels().anyMotorReleased());
    CHECK_FALSE(hal.enable);

    // Verify prepared reply immediately carries kWatchdogTripped.
    {
        const auto p = slave.preparedReply();
        link::FrameHeader h;
        link::CyclicState st;
        REQUIRE(link::decodeState(m.layout, slave.nodeId(), p.tx.data(), p.tx.size(), h, st) ==
                link::FrameError::None);
        CHECK((st.status & link::status_flag::kWatchdogTripped) != 0U);
    }

    // Now simulate DriveLink rebooting: sends empty command.
    m.layout.clear();
    m.epoch = 0;
    m.clock += 31000;
    (void)m.exchange(link::CyclicCommand{}, false);
    CHECK(slave.activeEpoch() == 0);
    CHECK_FALSE(slave.channels().configured());
    CHECK_FALSE(slave.channels().watchdogTripped()); // latch cleared on drop!

    // Next reply is empty and unconfigured with latch clear.
    const auto r = m.exchange(link::CyclicCommand{}, false);
    CHECK(r.cyc_err == link::FrameError::None);
    CHECK(r.state.epoch == 0);
    CHECK(r.state.status == link::status_flag::kUnconfigured);
}

TEST_CASE("LinkSlave unexpected packed transfer is ignored, counted and preserves mailbox state")
{
    FakeHal hal;
    LinkSlave slave(espBoard(), testIdentity(link::McuKind::Esp32s3), hal);
    REQUIRE(slave.init(0) == BoardError::None);

    // Slave expects UNPACKED transfer (no prior kMailboxFollows).
    REQUIRE_FALSE(slave.preparedReply().packed);

    // Build a packed request anyway (empty cmd + valid mailbox request).
    std::array<uint8_t, link::kEmptyCyclicFrameBytes> cmd_buf{};
    link::CyclicCommand cmd;
    REQUIRE(link::encodeCommand(link::Layout{}, slave.nodeId(), 3, cmd, cmd_buf.data(), cmd_buf.size()) == 13);

    link::MailboxEndpoint peer;
    REQUIRE(peer.send(link::msg::kHelloRequest, nullptr, 0));
    std::array<uint8_t, link::kMailboxFrameBytes> mbx_buf{};
    REQUIRE(link::encodeMailbox(mbx_buf.data(), mbx_buf.size(), {link::Kind::MailboxRequest, slave.nodeId(), 1},
                                peer.outgoing()) == link::kMailboxFrameBytes);

    std::array<uint8_t, kMaxTransferBytes> wire{};
    const size_t n = packRequest(link::Transport::I2c, link::Layout{}, cmd_buf, mbx_buf, wire.data(), wire.size());
    REQUIRE(n == 45);

    slave.onTransfer({wire.data(), n}, 100, true, 120);

    // Cyclic decoded, mailbox ignored, unexpected_packed incremented.
    CHECK(slave.counters().cyclic_good == 1);
    CHECK(slave.counters().mailbox_good == 0);
    CHECK(slave.counters().mailbox_errors == 0);
    CHECK(slave.stats().unexpected_packed == 1);
    // Mailbox did NOT process HELLO, so kMailboxPending is 0.
    link::FrameHeader h;
    link::CyclicState st;
    const auto p = slave.preparedReply();
    REQUIRE(link::decodeState(link::Layout{}, slave.nodeId(), p.tx.data(), p.tx.size(), h, st) ==
            link::FrameError::None);
    CHECK(h.seq == 3);
    CHECK((st.status & link::status_flag::kMailboxPending) == 0U);
}

TEST_CASE("LinkSlave sample_offset_us wraps across u32 and handles have_start false")
{
    // Start a second before the u32 wrap so the clock crosses it while
    // commands keep flowing (no watchdog trip on the way).
    constexpr TimeUs kBoot = 0xFFF0'0000U;
    FakeHal hal;
    LinkSlave slave(stmBoard(), testIdentity(), hal);
    REQUIRE(slave.init(kBoot) == BoardError::None);
    DirectMaster m(slave);
    m.clock = kBoot;

    auto cfg = request({encoder(0x00, 0x01, 0, 2)}, 1, 50);
    std::array<uint8_t, link::kMaxConfigureBytes> cfg_buf{};
    size_t n = link::encodeConfigureRequest(cfg, cfg_buf.data(), cfg_buf.size());
    uint8_t resp_id = 0;
    std::vector<uint8_t> body;
    REQUIRE(m.roundTrip(link::msg::kConfigureRequest, cfg_buf.data(), n, resp_id, body));
    std::array<uint8_t, 8> start_buf{};
    n = link::encodeStartRequest({1}, start_buf.data(), start_buf.size());
    REQUIRE(m.roundTrip(link::msg::kStartRequest, start_buf.data(), n, resp_id, body));

    m.layout = link::layoutOf(cfg);
    m.epoch = 1;
    // Walk the clock up to just before the u32 wrap, one tick at a time.
    constexpr TimeUs kNearWrap = 0xFFFFFFE0U;
    while (elapsedUs(kNearWrap, m.clock) > 1000U && elapsedUs(kNearWrap, m.clock) <= kMaxSpanUs) {
        (void)m.exchange(link::CyclicCommand{}, false);
    }
    REQUIRE(elapsedUs(kNearWrap, m.clock) <= 1000U);
    (void)m.exchange(link::CyclicCommand{}, false, elapsedUs(kNearWrap, m.clock));
    REQUIRE(m.clock == kNearWrap);
    hal.counts[0] = -42;
    (void)m.exchange(link::CyclicCommand{}, false, 1000, 0x50U); // start = -0x20, now = +0x30 -> offset = 0x50 (80 µs)
    const auto r1 = m.exchange(link::CyclicCommand{}, false, 1000, 30, false); // have_start = false for next reply
    CHECK(r1.cyc_err == link::FrameError::None);
    CHECK(r1.state.status == 0); // no watchdog trip across the wrap
    CHECK(r1.state.channels[0].count == -42);
    CHECK(r1.state.channels[0].sample_offset_us == 0x50U);

    // Reply built from have_start == false reports sample_offset_us == 0.
    const auto r2 = m.exchange(link::CyclicCommand{}, false, 1000, 30, true);
    CHECK(r2.cyc_err == link::FrameError::None);
    CHECK(r2.state.channels[0].sample_offset_us == 0U);
}

TEST_CASE("LinkSlave separate-frame entry points onCyclic and onMailbox")
{
    FakeHal hal;
    LinkSlave slave(stmBoard(), testIdentity(), hal);
    REQUIRE(slave.init(0) == BoardError::None);

    // Initial mailboxReply is a valid idle frame.
    {
        link::FrameHeader h;
        link::Fragment f;
        const auto mrep = slave.mailboxReply();
        REQUIRE(link::decodeMailbox(mrep.data(), mrep.size(), link::Kind::MailboxReply, slave.nodeId(), h, f) ==
                link::FrameError::None);
        CHECK(h.seq == 0);
        CHECK(f.fseq == 0);
        CHECK(f.ack == 0);
    }

    // Send COUNTERS over onMailbox separately from onCyclic, and verify
    // sample_offset_us stays relative to the previous cyclic exchange.
    auto cfg = request({encoder(0x00, 0x01, 0, 2)}, 1, 50);
    link::MailboxEndpoint peer;
    auto runSeparateMbx = [&](uint8_t req_id, const uint8_t *data, size_t len, uint8_t &out_id,
                              std::vector<uint8_t> &out_body, TimeUs &t) {
        REQUIRE(peer.send(req_id, data, len));
        uint8_t seq = 1;
        bool got = false;
        for (int i = 0; i < 60; ++i) {
            std::array<uint8_t, link::kMailboxFrameBytes> req{};
            REQUIRE(link::encodeMailbox(req.data(), req.size(), {link::Kind::MailboxRequest, slave.nodeId(), seq++},
                                        peer.outgoing()) == link::kMailboxFrameBytes);
            const auto rep_view = slave.mailboxReply();
            std::vector<uint8_t> rep_copy(rep_view.begin(), rep_view.end());
            slave.onMailbox(req, t);
            t += 100;

            link::FrameHeader h;
            link::Fragment f;
            REQUIRE(link::decodeMailbox(rep_copy.data(), rep_copy.size(), link::Kind::MailboxReply, slave.nodeId(), h,
                                        f) == link::FrameError::None);
            peer.incoming(f);
            if (peer.hasMessage()) {
                out_id = peer.messageId();
                out_body.assign(peer.message(), peer.message() + peer.messageBytes());
                peer.release();
                got = true;
            }
            if (got && !peer.wantsExchange()) {
                break;
            }
        }
        REQUIRE(got);
    };

    TimeUs t = 1000;
    std::array<uint8_t, link::kMaxConfigureBytes> cfg_buf{};
    size_t n = link::encodeConfigureRequest(cfg, cfg_buf.data(), cfg_buf.size());
    uint8_t rid = 0;
    std::vector<uint8_t> rbody;
    runSeparateMbx(link::msg::kConfigureRequest, cfg_buf.data(), n, rid, rbody, t);
    CHECK(rid == link::msg::kConfigureResponse);

    std::array<uint8_t, 8> start_buf{};
    n = link::encodeStartRequest({1}, start_buf.data(), start_buf.size());
    runSeparateMbx(link::msg::kStartRequest, start_buf.data(), n, rid, rbody, t);
    CHECK(rid == link::msg::kStartResponse);

    // First cyclic command switches layout; sample_offset_us is 120 µs.
    const link::Layout l = link::layoutOf(cfg);
    std::array<uint8_t, link::kMaxCommandFrameBytes> cbuf{};
    link::CyclicCommand cmd;
    cmd.epoch = 1;
    n = link::encodeCommand(l, slave.nodeId(), 1, cmd, cbuf.data(), cbuf.size());
    hal.counts[0] = 77;
    slave.onCyclic({cbuf.data(), n}, 5000, true, 5120);

    // An intervening mailbox exchange at t = 5400 does NOT reset
    // m_prev_cyclic_start (5000), so the cyclic reply's sample_offset_us is
    // 5400 - 5000 = 400 µs (still relative to the previous cyclic exchange!).
    std::array<uint8_t, link::kMailboxFrameBytes> idle_mbx{};
    REQUIRE(link::encodeMailbox(idle_mbx.data(), idle_mbx.size(), {link::Kind::MailboxRequest, slave.nodeId(), 99},
                                link::Fragment{}) == link::kMailboxFrameBytes);
    slave.onMailbox(idle_mbx, 5400);

    const auto cyc_rep = slave.cyclicReply();
    link::FrameHeader h;
    link::CyclicState st;
    REQUIRE(link::decodeState(l, slave.nodeId(), cyc_rep.data(), cyc_rep.size(), h, st) == link::FrameError::None);
    CHECK(st.channels[0].count == 77);
    CHECK(st.channels[0].sample_offset_us == 400);
}

// ---- Review fixes: START, epochs, reboots, watchdog, limits, counters ------

namespace {

bool logHas(const std::vector<std::string> &log, const std::string &entry)
{
    for (const auto &e : log) {
        if (e == entry) {
            return true;
        }
    }
    return false;
}

bool logHasPrefix(const std::vector<std::string> &log, const std::string &prefix)
{
    for (const auto &e : log) {
        if (e.rfind(prefix, 0) == 0) {
            return true;
        }
    }
    return false;
}

/// CONFIGURE over the mailbox; returns the response id and fills `body`.
uint8_t configureVia(DirectMaster &m, const link::ConfigureRequest &cfg, std::vector<uint8_t> &body,
                     const link::CyclicCommand &base = link::CyclicCommand{})
{
    std::array<uint8_t, link::kMaxConfigureBytes> buf{};
    const size_t n = link::encodeConfigureRequest(cfg, buf.data(), buf.size());
    REQUIRE(n > 0U);
    uint8_t rid = 0;
    REQUIRE(m.roundTrip(link::msg::kConfigureRequest, buf.data(), n, rid, body, 120, base));
    return rid;
}

link::RejectReason rejectedReason(const std::vector<uint8_t> &body)
{
    link::Rejected rej;
    REQUIRE(link::decodeRejected(body.data(), body.size(), rej));
    CHECK(rej.request_id == link::msg::kConfigureRequest);
    return rej.reason;
}

link::StartResult startVia(DirectMaster &m, uint16_t epoch, const link::CyclicCommand &base = link::CyclicCommand{})
{
    std::array<uint8_t, 8> buf{};
    const size_t n = link::encodeStartRequest({epoch}, buf.data(), buf.size());
    uint8_t rid = 0;
    std::vector<uint8_t> body;
    REQUIRE(m.roundTrip(link::msg::kStartRequest, buf.data(), n, rid, body, 120, base));
    REQUIRE(rid == link::msg::kStartResponse);
    link::StartResponse sr;
    REQUIRE(link::decodeStartResponse(body.data(), body.size(), sr));
    CHECK(sr.epoch == epoch);
    return sr.result;
}

/// CONFIGURE (accepted), START (Ok) and the switch transfer.
void bringUp(DirectMaster &m, const link::ConfigureRequest &cfg, const link::CyclicCommand &base = {},
             const link::CyclicCommand &first = {})
{
    std::vector<uint8_t> body;
    REQUIRE(configureVia(m, cfg, body, base) == link::msg::kConfigureResponse);
    link::ConfigureResponse cr;
    REQUIRE(link::decodeConfigureResponse(body.data(), body.size(), cr));
    REQUIRE(cr.accepted());
    REQUIRE(startVia(m, cfg.epoch, base) == link::StartResult::Ok);
    m.layout = link::layoutOf(cfg);
    m.epoch = cfg.epoch;
    (void)m.exchange(first, false);
    REQUIRE_FALSE(m.slave.pendingLayoutSwitch());
    REQUIRE(m.slave.wireEpoch() == cfg.epoch);
}

} // namespace

TEST_CASE("LinkSlave: a DriveLink reboot during a pending first START drops it, and a new plan with the same "
          "epoch is applied")
{
    FakeHal hal;
    LinkSlave slave(stmBoard(), testIdentity(), hal);
    REQUIRE(slave.init(0) == BoardError::None);
    DirectMaster m(slave);
    std::vector<uint8_t> body;

    // Old DriveLink: [servo] at epoch 1, START Ok, never switches; it stalls
    // and the watchdog latches while the switch is pending.
    const auto cfg_old = request({servo(0x09, 50, 1, hw::kNoUnit)}, 1, 20);
    REQUIRE(configureVia(m, cfg_old, body) == link::msg::kConfigureResponse);
    REQUIRE(startVia(m, 1) == link::StartResult::Ok);
    REQUIRE(slave.pendingLayoutSwitch());
    CHECK(slave.poll(m.clock + 30000));
    REQUIRE(slave.channels().watchdogTripped());
    m.clock += 30000;

    // New DriveLink: empty commands with kNewSession drop the started config.
    hal.take();
    link::CyclicCommand ns;
    ns.flags = link::command_flag::kNewSession;
    (void)m.exchange(ns, false);
    CHECK(slave.activeEpoch() == 0);
    CHECK_FALSE(slave.pendingLayoutSwitch());
    CHECK_FALSE(slave.channels().configured());
    CHECK_FALSE(slave.channels().watchdogTripped()); // the old session's latch is gone
    CHECK(logHas(hal.take(), "servoClose 0"));
    (void)m.exchange(link::CyclicCommand{}, false);
    m.mailbox.reset();

    // [motor, motor] at the same epoch 1: the same 11-byte command payload as
    // [servo], so only a fresh plan keeps the frames apart.
    const auto cfg_new = request({motor(0x08, 0x10, 20000, 1), motor(0x00, 0x11, 20000, 2)}, 1, 20);
    REQUIRE(configureVia(m, cfg_new, body) == link::msg::kConfigureResponse);
    REQUIRE(startVia(m, 1) == link::StartResult::Ok);
    CHECK(slave.activeLayout() == link::layoutOf(cfg_new));
    const auto open_log = hal.take();
    CHECK(logHas(open_log, "motorOpen 0"));
    CHECK(logHas(open_log, "motorOpen 1"));

    m.layout = link::layoutOf(cfg_new);
    m.epoch = 1;
    link::CyclicCommand run;
    run.arm_gen = 1;
    run.channels[0].duty = 1500;
    run.channels[1].duty = 1000;
    for (int i = 0; i < 3; ++i) {
        (void)m.exchange(run, false);
    }
    const auto run_log = hal.take();
    CHECK_FALSE(logHasPrefix(run_log, "servo"));
    CHECK(logHas(run_log, "motorWrite 0 1500 f"));
    CHECK(slave.channels().anyMotorReleased());
}

TEST_CASE("LinkSlave: kNewSession on a configured command while running drops the configuration")
{
    FakeHal hal;
    LinkSlave slave(stmBoard(), testIdentity(), hal);
    REQUIRE(slave.init(0) == BoardError::None);
    DirectMaster m(slave);
    bringUp(m, request({servo(0x09, 50, 1, hw::kNoUnit)}, 1, 20));

    link::CyclicCommand cmd;
    cmd.flags = link::command_flag::kNewSession;
    cmd.channels[0].output_us = 1500;
    hal.take();
    (void)m.exchange(cmd, false);
    CHECK(slave.activeEpoch() == 0);
    CHECK(slave.wireEpoch() == 0);
    CHECK_FALSE(slave.channels().configured());
    const auto log = hal.take();
    CHECK(logHas(log, "servoClose 0"));
    CHECK_FALSE(logHas(log, "servoWrite 0 1500")); // dropped, never applied
}

TEST_CASE("LinkSlave: CONFIGURE refuses a running or started epoch, only an accepted CONFIGURE holds a plan, "
          "and a late START retry is Ok")
{
    FakeHal hal;
    LinkSlave slave(stmBoard(), testIdentity(), hal);
    REQUIRE(slave.init(0) == BoardError::None);
    DirectMaster m(slave);
    std::vector<uint8_t> body;
    bringUp(m, request({servo(0x09, 50, 1, hw::kNoUnit)}, 1, 20));

    // A START retried after the switch (its first answer came late): Ok, and
    // nothing is reopened.
    hal.take();
    CHECK(startVia(m, 1) == link::StartResult::Ok);
    const auto retry_log = hal.take();
    CHECK_FALSE(logHasPrefix(retry_log, "servoOpen"));
    CHECK_FALSE(logHasPrefix(retry_log, "servoClose"));
    CHECK_FALSE(slave.pendingLayoutSwitch());
    CHECK(slave.wireEpoch() == 1);

    // The running epoch can't be configured again.
    REQUIRE(configureVia(m, request({servo(0x09, 50, 1, hw::kNoUnit)}, 1, 20), body) == link::msg::kRejected);
    CHECK(rejectedReason(body) == link::RejectReason::WrongState);

    // An accepted CONFIGURE (epoch 2) is dropped by a later refused one.
    REQUIRE(configureVia(m, request({servo(0x09, 50, 1, hw::kNoUnit)}, 2, 20), body) == link::msg::kConfigureResponse);
    REQUIRE(configureVia(m, request({servo(0x09, 50, 1, hw::kNoUnit)}, 1, 20), body) == link::msg::kRejected);
    CHECK(startVia(m, 2) == link::StartResult::NotConfigured);

    // ... and by a malformed one (timeout 0).
    REQUIRE(configureVia(m, request({servo(0x09, 50, 1, hw::kNoUnit)}, 2, 20), body) == link::msg::kConfigureResponse);
    REQUIRE(configureVia(m, request({servo(0x09, 50, 1, hw::kNoUnit)}, 3, 0), body) == link::msg::kRejected);
    CHECK(rejectedReason(body) == link::RejectReason::Malformed);
    CHECK(startVia(m, 2) == link::StartResult::NotConfigured);

    // ... and by one whose channels fail their checks (unsafe pin).
    REQUIRE(configureVia(m, request({servo(0x09, 50, 1, hw::kNoUnit)}, 2, 20), body) == link::msg::kConfigureResponse);
    REQUIRE(configureVia(m, request({motor(0x0F, 0x10, 20000)}, 3, 20), body) == link::msg::kConfigureResponse);
    CHECK(startVia(m, 2) == link::StartResult::NotConfigured);

    // A started, not yet switched epoch can't be configured again either.
    REQUIRE(configureVia(m, request({servo(0x09, 50, 1, hw::kNoUnit), servo(0x02, 50, 2, hw::kNoUnit)}, 2, 20), body) ==
            link::msg::kConfigureResponse);
    REQUIRE(startVia(m, 2) == link::StartResult::Ok);
    REQUIRE(slave.pendingLayoutSwitch());
    REQUIRE(configureVia(m, request({servo(0x09, 50, 1, hw::kNoUnit)}, 2, 20), body) == link::msg::kRejected);
    CHECK(rejectedReason(body) == link::RejectReason::WrongState);
    CHECK(startVia(m, 2) == link::StartResult::Ok); // the pending START still answers Ok
    CHECK(slave.activeLayout() == link::layoutOf(request({servo(0x09, 50, 1, hw::kNoUnit), servo(0x02, 50, 2, hw::kNoUnit)}, 2, 20)));
}

TEST_CASE("LinkSlave: wrong-epoch commands do not feed the watchdog")
{
    FakeHal hal;
    LinkSlave slave(stmBoard(), testIdentity(), hal);
    REQUIRE(slave.init(0) == BoardError::None);
    DirectMaster m(slave);
    link::CyclicCommand forced;
    forced.arm_gen = 3;
    forced.force_mask = 0x0001;
    bringUp(m, request({motor(0x08, 0x10, 20000, 1)}, 1, 20), link::CyclicCommand{}, forced);

    link::CyclicCommand run = forced;
    run.force_mask = 0;
    run.channels[0].duty = 10000;
    for (int i = 0; i < 3; ++i) {
        (void)m.exchange(run, false);
    }
    REQUIRE(slave.channels().anyMotorReleased());
    REQUIRE(hal.enable);

    // DriveLink's epoch goes wrong; it "disarms", but the aux applies nothing
    // and now trips once the timeout passes without a valid command.
    hal.take();
    m.epoch = 2;
    bool tripped = false;
    int ticks = 0;
    for (; ticks < 40 && !tripped; ++ticks) {
        const auto r = m.exchange(forced, false);
        tripped = r.cyc_err == link::FrameError::None && (r.state.status & link::status_flag::kWatchdogTripped) != 0U;
    }
    CHECK(tripped);
    CHECK(ticks >= 20); // not before the 20 ms timeout
    CHECK(ticks <= 23);
    CHECK(slave.channels().watchdogTripped());
    CHECK_FALSE(slave.channels().anyMotorReleased());
    CHECK_FALSE(hal.enable);
    CHECK(logHas(hal.take(), "motorWrite 0 0 f"));
    CHECK(slave.counters().cyclic_epoch_mismatches >= 20);

    // Right epoch, same generation: latched. A newer one releases.
    m.epoch = 1;
    (void)m.exchange(run, false);
    CHECK(slave.channels().watchdogTripped());
    CHECK_FALSE(slave.channels().anyMotorReleased());
    run.arm_gen = 4;
    (void)m.exchange(run, false);
    CHECK_FALSE(slave.channels().watchdogTripped());
    CHECK(slave.channels().anyMotorReleased());
}

TEST_CASE("LinkSlave: a now slightly older than the last command neither trips nor skews sample_offset_us")
{
    FakeHal hal;
    LinkSlave slave(stmBoard(), testIdentity(), hal);
    REQUIRE(slave.init(0) == BoardError::None);
    DirectMaster m(slave);
    bringUp(m, request({encoder(0x00, 0x01, 0, 2)}, 1, 20));

    // The exchange starts at `start` and is fed at start + 50; a timer that
    // sampled start + 10 runs after it.
    const TimeUs start = m.clock;
    (void)m.exchange(link::CyclicCommand{}, false, 1000, 50);
    CHECK_FALSE(slave.poll(start + 10));
    CHECK_FALSE(slave.channels().watchdogTripped());

    // A separate-frame mailbox handled with a `now` before the cyclic start:
    // the rebuilt reply's sample offset is 0, not ~71 minutes.
    std::array<uint8_t, link::kMailboxFrameBytes> idle{};
    REQUIRE(link::encodeMailbox(idle.data(), idle.size(), {link::Kind::MailboxRequest, slave.nodeId(), 1},
                                link::Fragment{}) == link::kMailboxFrameBytes);
    slave.onMailbox(idle, start - 5);
    link::FrameHeader h;
    link::CyclicState st;
    const auto rep = slave.cyclicReply();
    REQUIRE(link::decodeState(m.layout, slave.nodeId(), rep.data(), rep.size(), h, st) == link::FrameError::None);
    CHECK(st.channels[0].sample_offset_us == 0U);
}

TEST_CASE("LinkSlave: identity frame limits are validated at init and enforced at CONFIGURE")
{
    FakeHal hal;
    SlaveIdentity bad = testIdentity();
    bad.max_command_bytes = 12;
    LinkSlave s1(stmBoard(), bad, hal);
    CHECK(s1.init(0) == BoardError::FrameLimits);
    CHECK_FALSE(s1.ready());
    bad = testIdentity();
    bad.max_command_bytes = static_cast<uint16_t>(link::kMaxCommandFrameBytes + 1U);
    LinkSlave s2(stmBoard(), bad, hal);
    CHECK(s2.init(0) == BoardError::FrameLimits);
    bad = testIdentity();
    bad.max_state_bytes = static_cast<uint16_t>(link::kMaxStateFrameBytes + 1U);
    LinkSlave s3(stmBoard(), bad, hal);
    CHECK(s3.init(0) == BoardError::FrameLimits);

    // Room for one encoder in the state frame (13 + 8 bytes).
    SlaveIdentity id = testIdentity();
    id.max_state_bytes = 21;
    LinkSlave slave(stmBoard(), id, hal);
    REQUIRE(slave.init(0) == BoardError::None);
    DirectMaster m(slave);

    uint8_t rid = 0;
    std::vector<uint8_t> body;
    REQUIRE(m.roundTrip(link::msg::kHelloRequest, nullptr, 0, rid, body));
    link::Hello hello;
    REQUIRE(link::decodeHello(body.data(), body.size(), hello));
    CHECK(hello.max_state_bytes == 21);
    CHECK(hello.max_command_bytes == link::kMaxCommandFrameBytes);

    REQUIRE(configureVia(m, request({encoder(0x00, 0x01, 0, 2), encoder(0x06, 0x07, 0, 3)}, 1, 20), body) ==
            link::msg::kConfigureResponse);
    link::ConfigureResponse cr;
    REQUIRE(link::decodeConfigureResponse(body.data(), body.size(), cr));
    CHECK(cr.results[0] == link::ConfigResult::Ok);
    CHECK(cr.results[1] == link::ConfigResult::TooManyChannels);
    CHECK_FALSE(cr.accepted());
    CHECK(startVia(m, 1) == link::StartResult::NotConfigured);

    REQUIRE(configureVia(m, request({encoder(0x00, 0x01, 0, 2)}, 1, 20), body) == link::msg::kConfigureResponse);
    REQUIRE(link::decodeConfigureResponse(body.data(), body.size(), cr));
    CHECK(cr.accepted());
}

TEST_CASE("LinkSlave: init() restarts every counter")
{
    FakeHal hal;
    LinkSlave slave(stmBoard(), testIdentity(), hal);
    REQUIRE(slave.init(0) == BoardError::None);
    DirectMaster m(slave);
    bringUp(m, request({servo(0x09, 50, 1, hw::kNoUnit)}, 1, 20));
    REQUIRE(slave.poll(m.clock + 25000));

    // A fragment past a gap after the reset: out of order.
    link::Fragment stray;
    stray.fseq = 9;
    stray.msg_id = link::msg::kCountersRequest;
    stray.index = 1;
    stray.last = true;
    std::array<uint8_t, link::kMailboxFrameBytes> frame{};
    REQUIRE(link::encodeMailbox(frame.data(), frame.size(), {link::Kind::MailboxRequest, slave.nodeId(), 1}, stray) ==
            link::kMailboxFrameBytes);
    slave.onMailbox(frame, m.clock + 26000);
    REQUIRE(slave.counters().watchdog_trips == 1);
    REQUIRE(slave.stats().mailbox_out_of_order == 1);
    REQUIRE(slave.counters().cyclic_good > 0);

    REQUIRE(slave.init(m.clock + 30000) == BoardError::None);
    const link::Counters c = slave.counters();
    CHECK(c.cyclic_good == 0);
    CHECK(c.mailbox_good == 0);
    CHECK(c.mailbox_duplicates == 0);
    CHECK(c.watchdog_trips == 0);
    CHECK(slave.stats().mailbox_out_of_order == 0);
    CHECK(slave.stats().mailbox_dropped == 0);
    CHECK(slave.stats().unexpected_packed == 0);
}

TEST_CASE("LinkSlave: the reply storage is zero up to rx_capacity, and poll() keeps a prepared mailbox reply")
{
    FakeHal hal;
    LinkSlave slave(stmBoard(), testIdentity(), hal);
    REQUIRE(slave.init(0) == BoardError::None);
    DirectMaster m(slave);
    bringUp(m, request({servo(0x09, 50, 1, hw::kNoUnit)}, 1, 20));

    // Prepare a packed reply, then run it: the next (unpacked) reply must not
    // leave the old mailbox frame behind it.
    (void)m.exchange(link::CyclicCommand{}, true);
    const PreparedReply packed = slave.preparedReply();
    REQUIRE(packed.packed);
    const std::vector<uint8_t> mbx(packed.tx.begin() + 20, packed.tx.end()); // SPI L = 20 for [servo]
    REQUIRE(mbx.size() == link::kMailboxFrameBytes);

    // poll() trips the watchdog: the cyclic part is rebuilt, the mailbox part
    // (and its fragment) stays as it was.
    CHECK(slave.poll(m.clock + 25000));
    const PreparedReply after_trip = slave.preparedReply();
    REQUIRE(after_trip.packed);
    CHECK(std::vector<uint8_t>(after_trip.tx.begin() + 20, after_trip.tx.end()) == mbx);
    link::FrameHeader h;
    link::CyclicState st;
    REQUIRE(link::decodeState(m.layout, slave.nodeId(), after_trip.tx.data(), after_trip.tx.size(), h, st) ==
            link::FrameError::None);
    CHECK((st.status & link::status_flag::kWatchdogTripped) != 0U);

    m.clock += 25000;
    (void)m.exchange(link::CyclicCommand{}, false);
    const PreparedReply plain = slave.preparedReply();
    REQUIRE_FALSE(plain.packed);
    REQUIRE(plain.tx.size() == 20U);
    REQUIRE(plain.rx_capacity == 52U);
    for (size_t i = plain.tx.size(); i < plain.rx_capacity; ++i) {
        CHECK(plain.tx.data()[i] == 0U);
    }
}

TEST_CASE("LinkSlave: unexpected packed transfer and counter classes while a switch is pending")
{
    FakeHal hal;
    LinkSlave slave(stmBoard(), testIdentity(), hal);
    REQUIRE(slave.init(0) == BoardError::None);
    DirectMaster m(slave);
    bringUp(m, request({servo(0x09, 50, 1, hw::kNoUnit)}, 1, 20));
    std::vector<uint8_t> body;
    const auto cfg2 = request({servo(0x09, 50, 1, hw::kNoUnit), servo(0x02, 50, 2, hw::kNoUnit)}, 2, 20);
    REQUIRE(configureVia(m, cfg2, body) == link::msg::kConfigureResponse);
    REQUIRE(startVia(m, 2) == link::StartResult::Ok);
    REQUIRE(slave.pendingLayoutSwitch());

    // An L_old command (wire layout [servo], SPI L = 20) with a bad CRC is a
    // CRC error, not a header error from the longer L_new attempt.
    const link::Layout l_old = link::layoutOf(request({servo(0x09, 50, 1, hw::kNoUnit)}, 1, 20));
    std::array<uint8_t, kMaxTransferBytes> wire{};
    link::CyclicCommand cmd;
    cmd.epoch = 1;
    const size_t n = link::encodeCommand(l_old, slave.nodeId(), 77, cmd, wire.data(), wire.size());
    REQUIRE(n == 17U);
    wire[n - 1U] ^= 0xFFU;
    const link::Counters before = slave.counters();
    slave.onTransfer({wire.data(), 20}, m.clock, true, m.clock + 50);
    CHECK(slave.counters().cyclic_crc_errors == before.cyclic_crc_errors + 1U);
    CHECK(slave.counters().cyclic_header_errors == before.cyclic_header_errors);

    // An L_old command with a mailbox frame nobody announced: decoded, the
    // mailbox frame ignored and counted, the switch still pending.
    wire.fill(0);
    REQUIRE(link::encodeCommand(l_old, slave.nodeId(), 78, cmd, wire.data(), wire.size()) == 17U);
    link::MailboxEndpoint peer;
    REQUIRE(peer.send(link::msg::kHelloRequest, nullptr, 0));
    REQUIRE(link::encodeMailbox(wire.data() + 20, link::kMailboxFrameBytes,
                                {link::Kind::MailboxRequest, slave.nodeId(), 9}, peer.outgoing()) ==
            link::kMailboxFrameBytes);
    const uint32_t mbx_good = slave.counters().mailbox_good;
    slave.onTransfer({wire.data(), 52}, m.clock + 1000, true, m.clock + 1050);
    CHECK(slave.stats().unexpected_packed == 1U);
    CHECK(slave.counters().mailbox_good == mbx_good);
    CHECK(slave.pendingLayoutSwitch());
    CHECK(slave.counters().cyclic_good == before.cyclic_good + 1U);
}
