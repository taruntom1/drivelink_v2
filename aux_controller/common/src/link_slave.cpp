#include "drivelink/aux_common/link_slave.hpp"

#include <cstring>

namespace drivelink::aux_common {

namespace {

size_t maxSize(size_t a, size_t b) { return a > b ? a : b; }

FrameLimits frameLimitsOf(const SlaveIdentity &identity)
{
    return {identity.max_command_bytes, identity.max_state_bytes};
}

} // namespace

LinkSlave::LinkSlave(const Board &board, const SlaveIdentity &identity, Hal &hal)
    : m_board(board), m_identity(identity), m_hal(hal), m_bank(hal)
{
}

BoardError LinkSlave::init(TimeUs now)
{
    m_ready = false;
    m_bank.stop();
    const BoardError err = checkBoard(m_board);
    if (err != BoardError::None) {
        return err;
    }
    if (!frameLimitsValid(frameLimitsOf(m_identity))) {
        return BoardError::FrameLimits;
    }
    const uint8_t straps = m_hal.readStraps();
    m_node_id = drivelink::aux_common::nodeId(m_board, straps);

    m_mailbox.reset();
    m_active_layout.clear();
    m_active_epoch = 0;
    m_wire_layout.clear();
    m_wire_epoch = 0;
    m_pending_switch = false;
    m_has_staged_plan = false;
    m_staged_param_mask = 0;
    m_control_id = 0;
    m_completed_params.fill({});
    m_completed_resets.fill({});
    m_last_cyc_seq = 0;
    m_last_mbx_seq = 0;
    m_prev_cyclic_start = 0;
    m_have_prev_cyclic_start = false;
    m_expect_packed = false;
    m_counters = link::Counters{};
    m_unexpected_packed = 0;
    m_mailbox_base = m_mailbox.counters();
    m_trips_base = m_bank.watchdogTrips();

    m_ready = true;
    encodeIdleMailboxReply();
    buildCyclicReply(now);
    rebuildPreparedTransfer();
    return BoardError::None;
}

link::Counters LinkSlave::counters() const
{
    link::Counters c = m_counters;
    c.mailbox_duplicates = m_mailbox.counters().duplicates - m_mailbox_base.duplicates;
    c.watchdog_trips = m_bank.watchdogTrips() - m_trips_base;
    return c;
}

SlaveStats LinkSlave::stats() const
{
    SlaveStats s;
    s.unexpected_packed = m_unexpected_packed;
    s.mailbox_out_of_order = m_mailbox.counters().out_of_order - m_mailbox_base.out_of_order;
    s.mailbox_dropped = m_mailbox.counters().dropped - m_mailbox_base.dropped;
    return s;
}

void LinkSlave::onTransfer(std::span<const uint8_t> rx, TimeUs exchange_start, bool have_start, TimeUs now)
{
    if (!m_ready) {
        return;
    }
    m_bank.poll(now);

    const bool expected_packed = m_expect_packed;
    m_prev_cyclic_start = exchange_start;
    m_have_prev_cyclic_start = have_start;

    const CyclicOutcome cyc = processCyclic(rx, now);
    const link::Layout &mbx_layout = cyc.valid ? cyc.matched_layout : m_wire_layout;
    const TransferGeometry mbx_geom = transferGeometry(m_board.transport, mbx_layout);

    if (expected_packed) {
        if (!cyc.reset_mailbox) {
            if (rx.size() >= mbx_geom.rxBytes(true)) {
                processMailbox(rx.subspan(mbx_geom.rx_mailbox_offset, link::kMailboxFrameBytes), now);
            } else {
                ++m_counters.mailbox_errors;
            }
        }
    } else {
        size_t max_unpacked = mbx_geom.rx_cyclic_bytes;
        if (!cyc.valid && m_pending_switch) {
            max_unpacked =
                maxSize(max_unpacked, transferGeometry(m_board.transport, m_active_layout).rx_cyclic_bytes);
        }
        if (rx.size() > max_unpacked) {
            // Unexpected packed transfer (design §13): decode cyclic only,
            // ignore trailing bytes, count it, and keep mailbox state intact.
            ++m_unexpected_packed;
        }
    }

    if (cyc.reset_mailbox) {
        encodeIdleMailboxReply();
    }
    m_expect_packed = cyc.next_packed;
    if (m_expect_packed) {
        buildMailboxReply();
    }
    buildCyclicReply(now);
    rebuildPreparedTransfer();
}

void LinkSlave::onCyclic(std::span<const uint8_t> rx, TimeUs exchange_start, bool have_start, TimeUs now)
{
    if (!m_ready) {
        return;
    }
    m_bank.poll(now);
    m_prev_cyclic_start = exchange_start;
    m_have_prev_cyclic_start = have_start;
    const CyclicOutcome cyc = processCyclic(rx, now);
    if (cyc.reset_mailbox) {
        encodeIdleMailboxReply();
    }
    m_expect_packed = false;
    buildCyclicReply(now);
    rebuildPreparedTransfer();
}

void LinkSlave::onMailbox(std::span<const uint8_t> rx, TimeUs now)
{
    if (!m_ready) {
        return;
    }
    m_bank.poll(now);
    processMailbox(rx, now);
    buildMailboxReply();
    buildCyclicReply(now);
    rebuildPreparedTransfer();
}

bool LinkSlave::poll(TimeUs now)
{
    if (!m_ready) {
        return false;
    }
    const bool was_tripped = m_bank.watchdogTripped();
    const uint16_t old_faults = m_bank.faultMask();
    m_bank.poll(now);
    const bool completed = serviceControl(now);
    if (completed || m_bank.watchdogTripped() != was_tripped || m_bank.faultMask() != old_faults) {
        // Keep the already-prepared mailbox fragment. The next exchange
        // collects it before preparing one for the response just queued.
        buildCyclicReply(now);
        rebuildPreparedTransfer();
        return true;
    }
    return false;
}

PreparedReply LinkSlave::preparedReply() const
{
    PreparedReply r;
    if (!m_ready) {
        return r;
    }
    r.tx = {m_tx_buf.data(), m_tx_len};
    r.rx_capacity = m_rx_capacity;
    r.packed = m_expect_packed;
    return r;
}

LinkSlave::CyclicOutcome LinkSlave::processCyclic(std::span<const uint8_t> rx, TimeUs now)
{
    CyclicOutcome out;
    link::FrameHeader header;
    link::CyclicCommand cmd;
    link::FrameError err = link::FrameError::Short;

    enum class MatchKind : uint8_t {
        None,
        SwitchToActive,
        Active,
        PreSwitchWire,
        EpochMismatch,
        Empty,
    };
    MatchKind match = MatchKind::None;

    if (m_pending_switch) {
        // Try the newly started layout first; only switch if its epoch matches
        // the newly started epoch.
        link::FrameHeader h_new;
        link::CyclicCommand c_new;
        const link::FrameError err_new =
            link::decodeCommand(m_active_layout, m_node_id, rx.data(), rx.size(), h_new, c_new);
        if (err_new == link::FrameError::None && c_new.epoch == m_active_epoch) {
            header = h_new;
            cmd = c_new;
            out.matched_layout = m_active_layout;
            match = MatchKind::SwitchToActive;
        } else {
            // Until it switches, DriveLink sends the wire layout (L_old, or the
            // empty image): when nothing decodes, that attempt's error counts.
            if (!m_wire_layout.empty()) {
                err = link::decodeCommand(m_wire_layout, m_node_id, rx.data(), rx.size(), header, cmd);
                if (err == link::FrameError::None) {
                    out.matched_layout = m_wire_layout;
                    match = (cmd.epoch == m_wire_epoch) ? MatchKind::PreSwitchWire : MatchKind::EpochMismatch;
                }
            }
            if (match == MatchKind::None) {
                const link::FrameError err_empty =
                    link::decodeCommand(link::Layout{}, m_node_id, rx.data(), rx.size(), header, cmd);
                if (err_empty == link::FrameError::None) {
                    out.matched_layout.clear();
                    match = MatchKind::Empty;
                } else if (m_wire_layout.empty()) {
                    err = err_empty;
                }
            }
            if (match == MatchKind::None && err_new == link::FrameError::None) {
                header = h_new;
                cmd = c_new;
                out.matched_layout = m_active_layout;
                match = MatchKind::EpochMismatch;
            }
        }
    } else if (m_active_epoch != 0U) {
        link::Image image = link::Image::Configured;
        err = link::decodeRequest(m_active_layout, m_node_id, rx.data(), rx.size(), header, cmd, image);
        if (err == link::FrameError::None) {
            if (image == link::Image::Empty) {
                out.matched_layout.clear();
                match = MatchKind::Empty;
            } else {
                out.matched_layout = m_active_layout;
                match = (cmd.epoch == m_active_epoch) ? MatchKind::Active : MatchKind::EpochMismatch;
            }
        }
    } else {
        err = link::decodeCommand(link::Layout{}, m_node_id, rx.data(), rx.size(), header, cmd);
        if (err == link::FrameError::None) {
            out.matched_layout.clear();
            match = MatchKind::Empty;
        }
    }

    if (match == MatchKind::None) {
        if (err == link::FrameError::Crc) {
            ++m_counters.cyclic_crc_errors;
        } else {
            ++m_counters.cyclic_header_errors;
        }
        return out;
    }

    out.valid = true;
    m_last_cyc_seq = header.seq;
    if (match == MatchKind::EpochMismatch) {
        // Built for another configuration: counted and its SEQ echoed, but it
        // is not a valid command, so it neither feeds the watchdog (design
        // §6.1) nor drives anything.
        ++m_counters.cyclic_epoch_mismatches;
    } else {
        ++m_counters.cyclic_good;
        m_bank.feed(now, cmd.arm_gen);
    }
    out.next_packed = (cmd.flags & link::command_flag::kMailboxFollows) != 0U;

    if ((cmd.flags & link::command_flag::kNewSession) != 0U) {
        m_mailbox.reset();
        m_last_mbx_seq = 0;
        m_has_staged_plan = false;
        m_staged_param_mask = 0;
        m_control_id = 0;
        out.reset_mailbox = true;
        if (m_active_epoch != 0U) {
            // DriveLink started a new session (it rebooted) while this aux
            // holds a started configuration, switched or not: drop it, so the
            // new session neither inherits its channels nor its watchdog latch.
            dropConfig();
            return out;
        }
    }

    switch (match) {
    case MatchKind::SwitchToActive:
        m_wire_layout = m_active_layout;
        m_wire_epoch = m_active_epoch;
        m_pending_switch = false;
        m_bank.apply(cmd, now);
        break;
    case MatchKind::Active:
        m_bank.apply(cmd, now);
        break;
    case MatchKind::Empty:
        // One-time transition: drop config only once a configured wire layout
        // has run (m_wire_epoch != 0 covers both running and mid-reconfig
        // DriveLink reboot, without dropping during first START bring-up).
        if (m_wire_epoch != 0U) {
            dropConfig();
        }
        break;
    case MatchKind::PreSwitchWire:
    case MatchKind::EpochMismatch:
    case MatchKind::None:
        break;
    }

    return out;
}

void LinkSlave::processMailbox(std::span<const uint8_t> rx, TimeUs now)
{
    link::FrameHeader header;
    link::Fragment frag;
    const link::FrameError err =
        link::decodeMailbox(rx.data(), rx.size(), link::Kind::MailboxRequest, m_node_id, header, frag);
    if (err != link::FrameError::None) {
        ++m_counters.mailbox_errors;
        return;
    }
    ++m_counters.mailbox_good;
    m_last_mbx_seq = header.seq;
    m_mailbox.incoming(frag);
    dispatchMailbox(now);
}

void LinkSlave::dispatchMailbox(TimeUs now)
{
    if (!m_mailbox.hasMessage() || m_mailbox.sending() || m_control_id != 0U) {
        return;
    }
    const uint8_t id = m_mailbox.messageId();
    const uint8_t *body = m_mailbox.message();
    const size_t len = m_mailbox.messageBytes();

    switch (id) {
    case link::msg::kHelloRequest:
        if (!link::decodeEmptyRequest(body, len)) {
            sendRejected(id, link::RejectReason::Malformed);
        } else {
            handleHello();
        }
        break;
    case link::msg::kConfigureRequest:
        handleConfigure(body, len);
        break;
    case link::msg::kStartRequest:
        handleStart(body, len, now);
        break;
    case link::msg::kSetClosedLoopParamsRequest:
    case link::msg::kResetIntegratorsRequest:
        handleControlRequest(id, body, len);
        break;
    case link::msg::kCountersRequest:
        if (!link::decodeEmptyRequest(body, len)) {
            sendRejected(id, link::RejectReason::Malformed);
        } else {
            handleCounters();
        }
        break;
    default:
        sendUnsupported(id);
        break;
    }
    m_mailbox.release();
}

void LinkSlave::handleHello()
{
    link::Hello &h = m_scratch_hello;
    h = link::Hello{};
    h.link_version = link::kVersion;
    h.fw_major = m_identity.fw_major;
    h.fw_minor = m_identity.fw_minor;
    h.fw_patch = m_identity.fw_patch;
    h.build_id = m_identity.build_id;
    h.mcu = m_identity.mcu;
    h.unique_id_len = m_identity.unique_id_len <= link::kMaxUniqueIdBytes
                          ? m_identity.unique_id_len
                          : static_cast<uint8_t>(link::kMaxUniqueIdBytes);
    for (size_t i = 0; i < h.unique_id_len; ++i) {
        h.unique_id[i] = m_identity.unique_id[i];
    }
    h.transport = m_board.transport;
    h.program = link::Program::App;
    h.max_channels = m_board.max_channels;
    h.max_command_bytes = m_identity.max_command_bytes;
    h.max_state_bytes = m_identity.max_state_bytes;
    h.pin_count = static_cast<uint8_t>(m_board.pins.size());
    for (size_t i = 0; i < m_board.pins.size(); ++i) {
        h.pins[i] = m_board.pins[i];
    }

    const size_t n = link::encodeHello(h, m_resp_buf.data(), m_resp_buf.size());
    if (n > 0U) {
        (void)m_mailbox.send(link::msg::kHelloResponse, m_resp_buf.data(), n);
    }
}

void LinkSlave::handleConfigure(const uint8_t *body, size_t len)
{
    // Only an accepted CONFIGURE holds a plan for START; any other answer
    // drops the one held.
    m_has_staged_plan = false;
    m_staged_param_mask = 0;
    if (!link::decodeConfigureRequest(body, len, m_scratch_configure) || !configureNodeValid(m_scratch_configure)) {
        sendRejected(link::msg::kConfigureRequest, link::RejectReason::Malformed);
        return;
    }
    if (m_bank.anyMotorReleased()) {
        sendRejected(link::msg::kConfigureRequest, link::RejectReason::WrongState);
        return;
    }
    // Frames carry no length: the epoch alone tells an old layout's commands
    // from a new one's, so a running or started epoch is never reused.
    const uint16_t epoch = m_scratch_configure.epoch;
    if (epoch == m_wire_epoch || epoch == m_active_epoch) {
        sendRejected(link::msg::kConfigureRequest, link::RejectReason::WrongState);
        return;
    }
    link::ConfigureResponse resp = checkConfigure(m_board, m_scratch_configure, m_scratch_plan);
    checkFrameLimits(m_scratch_configure, frameLimitsOf(m_identity), resp);
    if (resp.accepted()) {
        m_staged_plan = m_scratch_plan;
        m_has_staged_plan = true;
    }
    const size_t n = link::encodeConfigureResponse(resp, m_resp_buf.data(), m_resp_buf.size());
    if (n > 0U) {
        (void)m_mailbox.send(link::msg::kConfigureResponse, m_resp_buf.data(), n);
    }
}

void LinkSlave::handleStart(const uint8_t *body, size_t len, TimeUs now)
{
    link::StartRequest req;
    if (!link::decodeStartRequest(body, len, req)) {
        sendRejected(link::msg::kStartRequest, link::RejectReason::Malformed);
        return;
    }
    if (m_bank.anyMotorReleased()) {
        sendRejected(link::msg::kStartRequest, link::RejectReason::WrongState);
        return;
    }

    link::StartResponse resp;
    resp.epoch = req.epoch;
    if (m_has_staged_plan) {
        // A newly accepted CONFIGURE always wins over an earlier START.
        if (m_staged_plan.epoch != req.epoch) {
            resp.result = link::StartResult::EpochMismatch;
        } else if (!haveStagedParams()) {
            sendRejected(link::msg::kStartRequest, link::RejectReason::WrongState);
            return;
        } else {
            m_bank.start(m_staged_plan, now, m_staged_params);
            m_active_layout = m_staged_plan.layout();
            m_active_epoch = m_staged_plan.epoch;
            m_has_staged_plan = false;
            m_completed_params.fill({});
            m_completed_resets.fill({});
            for (uint8_t i = 0; i < m_staged_plan.count; ++i) {
                if ((m_staged_param_mask & (1U << i)) != 0U) {
                    m_completed_params[i] = m_staged_params[i].address;
                }
            }
            m_pending_switch = true;
            resp.result = link::StartResult::Ok;
        }
    } else if (m_active_epoch != 0U && req.epoch == m_active_epoch) {
        // A retried START for the configuration already started, switched to
        // or not (its first answer was lost or late): Ok, nothing changes.
        resp.result = link::StartResult::Ok;
    } else {
        resp.result = link::StartResult::NotConfigured;
    }

    const size_t n = link::encodeStartResponse(resp, m_resp_buf.data(), m_resp_buf.size());
    if (n > 0U) {
        (void)m_mailbox.send(link::msg::kStartResponse, m_resp_buf.data(), n);
    }
}

bool LinkSlave::haveStagedParams() const
{
    for (uint8_t i = 0; i < m_staged_plan.count; ++i) {
        if (m_staged_plan.channels[i].config.cls == link::ChannelClass::ClosedLoop &&
            (m_staged_param_mask & (1U << i)) == 0U) {
            return false;
        }
    }
    return true;
}

void LinkSlave::handleControlRequest(uint8_t id, const uint8_t *body, size_t len)
{
    const bool gains = id == link::msg::kSetClosedLoopParamsRequest;
    link::ClosedLoopParams request;
    const bool valid = gains ? link::decodeClosedLoopParams(body, len, request)
                             : link::decodeClosedLoopAddress(body, len, request.address);
    if (!valid) {
        sendRejected(id, link::RejectReason::Malformed);
        return;
    }
    const auto &address = request.address;
    const uint8_t channel = address.channel;
    const auto bit = static_cast<uint16_t>(1U << channel);
    if (gains && m_has_staged_plan && address.epoch == m_staged_plan.epoch && channel < m_staged_plan.count &&
        m_staged_plan.channels[channel].config.cls == link::ChannelClass::ClosedLoop) {
        if ((m_staged_param_mask & bit) == 0U || m_staged_params[channel].address != address) {
            m_staged_params[channel] = request;
            m_staged_param_mask = static_cast<uint16_t>(m_staged_param_mask | bit);
        }
        acknowledgeControl(id, address);
        return;
    }
    if (address.epoch != m_active_epoch || channel >= m_active_layout.size() ||
        m_active_layout.at(channel) != link::ChannelClass::ClosedLoop) {
        sendRejected(id, link::RejectReason::WrongState);
        return;
    }
    const auto &completed = gains ? m_completed_params[channel] : m_completed_resets[channel];
    if (completed == address) {
        acknowledgeControl(id, address);
    } else if (m_pending_switch) {
        sendRejected(id, link::RejectReason::WrongState);
    } else {
        m_control_request = request;
        m_control_id = id;
    }
}

void LinkSlave::acknowledgeControl(uint8_t id, const link::ClosedLoopAddress &address)
{
    const size_t n = link::encodeClosedLoopAddress(address, m_resp_buf.data(), m_resp_buf.size());
    (void)m_mailbox.send(link::msg::responseTo(id), m_resp_buf.data(), n);
}

bool LinkSlave::serviceControl(TimeUs now)
{
    if (m_control_id == 0U) {
        (void)m_bank.serviceControl(now);
        return false;
    }
    const bool gains = m_control_id == link::msg::kSetClosedLoopParamsRequest;
    const auto &address = m_control_request.address;
    const ChannelBank::ControlUpdate update{address.channel, gains ? &m_control_request : nullptr};
    if (!m_bank.serviceControl(now, &update)) {
        return false;
    }
    auto &completed = gains ? m_completed_params : m_completed_resets;
    completed[address.channel] = address;
    acknowledgeControl(m_control_id, address);
    m_control_id = 0;
    return true;
}

void LinkSlave::handleCounters()
{
    const link::Counters c = counters();
    const size_t n = link::encodeCounters(c, m_resp_buf.data(), m_resp_buf.size());
    if (n > 0U) {
        (void)m_mailbox.send(link::msg::kCountersResponse, m_resp_buf.data(), n);
    }
}

void LinkSlave::sendRejected(uint8_t request_id, link::RejectReason reason)
{
    const link::Rejected rej{request_id, reason};
    const size_t n = link::encodeRejected(rej, m_resp_buf.data(), m_resp_buf.size());
    if (n > 0U) {
        (void)m_mailbox.send(link::msg::kRejected, m_resp_buf.data(), n);
    }
}

void LinkSlave::sendUnsupported(uint8_t request_id)
{
    const size_t n = link::encodeUnsupported(request_id, m_resp_buf.data(), m_resp_buf.size());
    if (n > 0U) {
        (void)m_mailbox.send(link::msg::kUnsupported, m_resp_buf.data(), n);
    }
}

void LinkSlave::dropConfig()
{
    m_bank.stop();
    m_active_layout.clear();
    m_active_epoch = 0;
    m_wire_layout.clear();
    m_wire_epoch = 0;
    m_pending_switch = false;
    m_has_staged_plan = false;
    m_staged_param_mask = 0;
    m_control_id = 0;
}

void LinkSlave::buildCyclicReply(TimeUs now)
{
    link::CyclicState state;
    state.session_id = m_identity.session_id;
    state.epoch = m_wire_epoch;

    uint8_t status = 0;
    if (m_bank.watchdogTripped()) {
        status = static_cast<uint8_t>(status | link::status_flag::kWatchdogTripped);
    }
    if (m_wire_epoch == 0U) {
        status = static_cast<uint8_t>(status | link::status_flag::kUnconfigured);
    }
    if (m_mailbox.wantsExchange()) {
        status = static_cast<uint8_t>(status | link::status_flag::kMailboxPending);
    }
    state.status = status;

    // While a switch is pending the wire layout's channels are closed (or it
    // is empty): their fields and fault bits read 0, and DriveLink ignores
    // them until it switches (docs/protocol/aux-link.md, START).
    if (!m_pending_switch && m_wire_epoch != 0U) {
        state.fault_mask = m_bank.faultMask();
        m_bank.readState(state);
        const uint32_t offset = m_have_prev_cyclic_start ? sinceUs(now, m_prev_cyclic_start) : 0U;
        for (size_t i = 0; i < m_wire_layout.size(); ++i) {
            if (m_wire_layout.at(i) == link::ChannelClass::Encoder) {
                state.channels[i].sample_offset_us = offset;
            }
        }
    }

    m_cyc_reply_len =
        link::encodeState(m_wire_layout, m_node_id, m_last_cyc_seq, state, m_cyc_reply.data(), m_cyc_reply.size());
}

void LinkSlave::buildMailboxReply()
{
    const link::Fragment frag = m_mailbox.outgoing();
    const link::FrameHeader header{link::Kind::MailboxReply, m_node_id, m_last_mbx_seq};
    m_mbx_reply_len = link::encodeMailbox(m_mbx_reply.data(), m_mbx_reply.size(), header, frag);
}

void LinkSlave::encodeIdleMailboxReply()
{
    const link::Fragment idle;
    const link::FrameHeader header{link::Kind::MailboxReply, m_node_id, 0};
    m_mbx_reply_len = link::encodeMailbox(m_mbx_reply.data(), m_mbx_reply.size(), header, idle);
}

void LinkSlave::rebuildPreparedTransfer()
{
    const std::span<const uint8_t> cyc{m_cyc_reply.data(), m_cyc_reply_len};
    const std::span<const uint8_t> mbx = m_expect_packed ? std::span<const uint8_t>{m_mbx_reply.data(), m_mbx_reply_len}
                                                         : std::span<const uint8_t>{};
    m_tx_len = packReply(m_board.transport, m_wire_layout, cyc, mbx, m_tx_buf.data(), m_tx_buf.size());

    size_t rx_cap = transferGeometry(m_board.transport, m_wire_layout).rxBytes(true);
    if (m_pending_switch) {
        rx_cap = maxSize(rx_cap, transferGeometry(m_board.transport, m_active_layout).rxBytes(true));
    }
    m_rx_capacity = rx_cap; // at most kMaxTransferBytes, the size of m_tx_buf

    // A driver may clock the buffer up to rx_capacity: past the reply it must
    // read zeros, never an older reply's still-valid mailbox frame.
    if (m_rx_capacity > m_tx_len) {
        std::memset(m_tx_buf.data() + m_tx_len, 0, m_rx_capacity - m_tx_len);
    }
}

} // namespace drivelink::aux_common
