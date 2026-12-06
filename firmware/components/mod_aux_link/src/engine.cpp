#include "mod_aux_link/engine.hpp"

#include "core_os/atomics.hpp"

#include <cstring>
#include <limits>

namespace mod_aux_link {

// The command slots, force bits and fault mask are read and written from the
// monitor and other modules' contexts.
static_assert(core_os::lockFreeAtomic<uint16_t>() && core_os::lockFreeAtomic<uint32_t>());

namespace {

constexpr uint32_t packServo(uint16_t output_us, uint16_t fallback_us)
{
    return static_cast<uint32_t>(output_us) | (static_cast<uint32_t>(fallback_us) << 16U);
}

} // namespace

AuxLinkEngine::AuxLinkEngine(mod_bus::Bus &bus, const EngineConfig &config)
    : m_bus(bus), m_config(config), m_transport(mod_bus::transportOf(bus.framing()))
{
    m_configure.count = 0;
    recomputeTimeout();
}

// ---- Channels -----------------------------------------------------------------

int AuxLinkEngine::addChannel(const link::ChannelConfig &config, uint16_t owner)
{
    if (m_exchanges_started || m_configure.count >= link::kMaxChannels ||
        config.cls == link::ChannelClass::ClosedLoop || // Runtime added in Phase 8b.
        !link::isChannelClass(static_cast<uint8_t>(config.cls))) {
        return -1;
    }
    const size_t index = m_configure.count;
    m_configure.channels[index] = config;
    m_configure.count = static_cast<uint8_t>(index + 1U);
    m_owners[index] = owner;
    m_results[index] = link::ConfigResult::Ok;
    m_target_layout.add(config.cls);
    if (config.cls == link::ChannelClass::Motor) {
        m_motor_mask = static_cast<uint16_t>(m_motor_mask | (1U << index));
    }
    recomputeTimeout(); // the exchange time grows with the layout
    return static_cast<int>(index);
}

void AuxLinkEngine::setDuty(size_t channel, int16_t duty)
{
    if (channel < m_configure.count) {
        m_commands[channel].store(static_cast<uint16_t>(duty), std::memory_order_relaxed);
    }
}

void AuxLinkEngine::setServo(size_t channel, uint16_t output_us, uint16_t fallback_us)
{
    if (channel < m_configure.count) {
        m_commands[channel].store(packServo(output_us, fallback_us), std::memory_order_seq_cst);
    }
}

void AuxLinkEngine::setServoHalf(size_t channel, uint16_t value, bool fallback)
{
    if (channel >= m_configure.count) {
        return;
    }
    // One CAS on the slot, so a write of one half never puts back a stale
    // other half (the monitor stops the output while the loop sets the
    // fallback). Sequentially consistent: the servo logic's stop epochs
    // order their writes against these.
    auto &slot = m_commands[channel];
    uint32_t old = slot.load(std::memory_order_seq_cst);
    uint32_t next = 0;
    do {
        next = fallback ? packServo(static_cast<uint16_t>(old & 0xFFFFU), value)
                        : packServo(value, static_cast<uint16_t>(old >> 16U));
    } while (!slot.compare_exchange_weak(old, next, std::memory_order_seq_cst, std::memory_order_seq_cst));
}

void AuxLinkEngine::setForced(size_t channel, bool forced)
{
    if (channel >= link::kMaxChannels) {
        return;
    }
    const auto bit = static_cast<uint16_t>(1U << channel);
    // Sequentially consistent: the actuator logic's stop epochs order a
    // monitor force against a racing release.
    if (forced) {
        m_forced.fetch_or(bit, std::memory_order_seq_cst);
    } else {
        m_forced.fetch_and(static_cast<uint16_t>(~bit), std::memory_order_seq_cst);
    }
}

// ---- Timing and arming ----------------------------------------------------------

void AuxLinkEngine::setTiming(uint32_t period_us, uint16_t timeout_param_ms)
{
    if (m_timing_set && period_us == m_period_us && timeout_param_ms == m_timeout_param_ms) {
        return;
    }
    m_timing_set = true;
    m_period_us = period_us;
    m_timeout_param_ms = timeout_param_ms;
    recomputeTimeout();
}

void AuxLinkEngine::recomputeTimeout()
{
    // The floor (design §6.1): three loop periods, the stall margin, and one
    // cyclic plus one mailbox exchange of this node's layout.
    const link::TransferGeometry geometry = link::transferGeometry(m_transport, m_target_layout);
    m_bus.setBudget(m_config.node_id, geometry.rxBytes(true), geometry.txBytes(true));
    const uint64_t floor_us = 3ULL * m_period_us + kTimeoutMarginUs +
                              m_bus.exchangeTimeUs(geometry.rxBytes(true), geometry.txBytes(true));
    const uint64_t floor_ms = (floor_us + 999U) / 1000U;
    const uint16_t param = m_timeout_param_ms;
    if (floor_ms > kMaxTimeoutMs) {
        m_too_short = true;
        m_effective_ms = param != 0U ? param : kMaxTimeoutMs;
    } else {
        m_too_short = param != 0U && param < floor_ms;
        m_effective_ms = param != 0U ? param : static_cast<uint16_t>(floor_ms);
    }
    if (m_effective_ms == 0U) {
        m_effective_ms = 1U;
    }
}

void AuxLinkEngine::setArmed(bool armed)
{
    if (armed && !m_armed) {
        ++m_arm_gen;
    }
    m_armed = armed;
}

// ---- The tick -------------------------------------------------------------------

void AuxLinkEngine::poll(int64_t now_us)
{
    for (size_t i = 0; i < m_configure.count; ++i) {
        m_readings[i].fresh = false;
    }

    if (m_cur.valid && !m_cur.polled) {
        const mod_bus::Exchange result = m_bus.poll(m_config.node_id);
        const uint32_t session = m_cur.session;
        if (result.status == mod_bus::ExchangeStatus::Pending) {
            // Still on the bus: no reply this cycle. Poll it again next tick;
            // no new exchange starts until it ends (the bus allows one).
            if (!m_cur.late) {
                m_cur.late = true;
                ++m_counters.reply_late;
            }
            if (!m_cur.ignore_reply) {
                lostCycle();
            }
        } else {
            m_cur.polled = true;
            m_cur.start_us = result.start_us;
            m_cur.have_start = result.have_start;
            if (m_cur.late) {
                // Ended after its cycle, which already counted as lost: the
                // reply (and its mailbox frame) is discarded.
            } else if (result.status == mod_bus::ExchangeStatus::Done) {
                processReply(result, now_us);
            } else {
                ++m_counters.bus_errors;
                if (!m_cur.ignore_reply) {
                    lostCycle();
                }
            }
            // Every mailbox exchange counts towards a stalled request, whether
            // its reply came or not.
            if (m_cur.packed && session == m_session) {
                serviceSession(now_us);
            }
        }
    }

    switch (m_phase) {
    case Phase::Hold:
        if (now_us - m_hold_until_us >= 0) {
            restartSession();
        }
        break;
    case Phase::Running:
        if (now_us - m_last_good_us > static_cast<int64_t>(m_effective_ms) * 1000) {
            // No good reply for the effective timeout: the aux's watchdog has
            // tripped by now.
            lostWhileArmed();
            restartSession();
        } else if (!m_armed && m_configure.count > 0U && m_good_since_switch &&
                   m_configure.timeout_ms != m_effective_ms) {
            // A new effective timeout reaches the aux only by a new
            // CONFIGURE, which runs only while disarmed.
            sendConfigure();
        }
        break;
    case Phase::AwaitDisarm:
        if (!m_armed) {
            sendConfigure();
        }
        break;
    case Phase::SwitchOld:
    case Phase::SwitchNew:
        if (m_armed) {
            hold(now_us); // armed since START Ok: no switch while armed
        }
        break;
    default:
        break;
    }

    if (m_armed && state() != LinkState::Cyclic) {
        // Armed implies cyclic: an ARM that raced a session restart (LinkDown
        // is raised after this poll) still disarms the device.
        lostWhileArmed();
    }
}

void AuxLinkEngine::startExchange(int64_t now_us)
{
    m_exchanges_started = true;
    if (m_cur.valid && !m_cur.polled) {
        return; // the last exchange is still pending on the bus
    }

    Request request;
    request.seq = ++m_cyc_seq;
    request.arm_gen = m_arm_gen;
    request.session = m_session;
    request.packed = m_next_packed;

    bool may_announce = true;
    switch (m_phase) {
    case Phase::NewSession:
        request.flags = link::command_flag::kNewSession;
        may_announce = false; // the mailbox starts once a reply echoes the flag
        break;
    case Phase::SwitchOld:
        may_announce = false; // one more command in the old layout, cyclic-only next
        break;
    case Phase::SwitchNew:
        m_wire_layout = m_target_layout;
        m_wire_epoch = m_pending_epoch;
        request.ignore_reply = true; // its reply was prepared in the old layout
        may_announce = false;
        break;
    case Phase::Hold:
        may_announce = false;
        break;
    default:
        break;
    }
    request.layout = m_wire_layout;
    request.epoch = m_wire_epoch;

    const bool announce = may_announce && (m_mailbox.wantsExchange() || m_awaiting != 0U || m_peer_pending);
    if (announce) {
        request.flags = static_cast<uint8_t>(request.flags | link::command_flag::kMailboxFollows);
    }

    link::CyclicCommand command;
    command.arm_gen = request.arm_gen;
    command.flags = request.flags;
    command.epoch = request.epoch;
    if (!request.layout.empty()) {
        command.force_mask = static_cast<uint16_t>(m_forced.load(std::memory_order_relaxed) & m_motor_mask);
        for (size_t i = 0; i < request.layout.size(); ++i) {
            const uint32_t value = m_commands[i].load(std::memory_order_relaxed);
            switch (request.layout.at(i)) {
            case link::ChannelClass::Motor: {
                const auto duty = static_cast<int16_t>(static_cast<uint16_t>(value));
                command.channels[i].duty = duty == std::numeric_limits<int16_t>::min() ? -link::kDutyFullScale : duty;
                break;
            }
            case link::ChannelClass::Servo:
                command.channels[i].output_us = static_cast<uint16_t>(value);
                command.channels[i].fallback_us = static_cast<uint16_t>(value >> 16U);
                break;
            case link::ChannelClass::Encoder:
            case link::ChannelClass::ClosedLoop:
                break;
            }
        }
    }

    const size_t cyclic_len =
        link::encodeCommand(request.layout, m_config.node_id, request.seq, command, m_cyc_buf.data(), m_cyc_buf.size());
    std::span<const uint8_t> mailbox;
    if (request.packed) {
        const link::Fragment fragment = m_mailbox.outgoing();
        const link::FrameHeader header{link::Kind::MailboxRequest, m_config.node_id, ++m_mbx_seq};
        if (link::encodeMailbox(m_mbx_buf.data(), m_mbx_buf.size(), header, fragment) == link::kMailboxFrameBytes) {
            mailbox = m_mbx_buf;
        }
    }
    const size_t len = link::packRequest(m_transport, request.layout, {m_cyc_buf.data(), cyclic_len}, mailbox,
                                         m_tx_buf.data(), m_tx_buf.size());
    const link::TransferGeometry geometry = link::transferGeometry(m_transport, request.layout);
    request.valid =
        len != 0U && m_bus.start(m_config.node_id, {m_tx_buf.data(), len}, geometry.txBytes(request.packed));
    if (!request.valid) {
        ++m_counters.bus_errors;
    }

    m_next_packed = announce;
    m_prev = m_cur;
    m_cur = request;

    if (m_phase == Phase::SwitchOld) {
        m_phase = Phase::SwitchNew;
    } else if (m_phase == Phase::SwitchNew) {
        enterRunning(now_us);
    }
}

// ---- Replies --------------------------------------------------------------------

void AuxLinkEngine::processReply(const mod_bus::Exchange &result, int64_t now_us)
{
    const Request &request = m_cur;
    const uint32_t session = request.session;

    link::FrameHeader header;
    link::CyclicState state;
    link::Image image = link::Image::Configured;
    const link::FrameError error = link::decodeReply(request.layout, m_config.node_id, result.rx.data(),
                                                     result.rx.size(), header, state, image);
    if (!request.ignore_reply) {
        m_bus.checkedReply(m_config.node_id, error == link::FrameError::None);
    }
    if (request.ignore_reply) {
        // The switch transfer: the aux prepared this reply in the old layout.
    } else if (error != link::FrameError::None) {
        countFrameError(error);
        lostCycle();
    } else if (auxRestarted(state, image, now_us)) {
        // A rebooted aux, or one that dropped its configuration, echoes none
        // of our requests: these checks need no SEQ.
    } else if (!m_prev.valid || header.seq != m_prev.seq) {
        // The aux did not get the previous request: this reply is older.
        ++m_counters.seq_errors;
        lostCycle();
    } else {
        handleState(state, image, now_us);
    }

    // The aux prepares each reply before it gets the request, so a reply
    // that does not echo a new-session command predates its mailbox reset.
    if (request.packed && session == m_session && m_phase != Phase::NewSession) {
        const link::TransferGeometry geometry = link::transferGeometry(m_transport, request.layout);
        if (result.rx.size() >= geometry.txBytes(true)) {
            handleMailboxFrame(result.rx.data() + geometry.tx_mailbox_offset, link::kMailboxFrameBytes);
        } else {
            countFrameError(link::FrameError::Short);
        }
    }
}

bool AuxLinkEngine::auxRestarted(const link::CyclicState &state, link::Image image, int64_t now_us)
{
    (void)now_us;
    if (m_have_aux_session && state.session_id != m_aux_session) {
        // The aux rebooted.
        m_aux_reset = true;
        m_reset_old = m_aux_session;
        m_reset_new = state.session_id;
        ++m_reset_count;
        m_aux_session = state.session_id;
        lostCycle();
        if (m_phase != Phase::NewSession && m_phase != Phase::Hold) {
            lostWhileArmed();
            restartSession();
        }
        return true;
    }
    m_aux_session = state.session_id;
    m_have_aux_session = true;
    if (m_phase == Phase::Running && !m_target_layout.empty() && m_good_since_switch &&
        (image == link::Image::Empty || (state.status & link::status_flag::kUnconfigured) != 0U)) {
        // The aux dropped its configuration.
        lostCycle();
        lostWhileArmed();
        restartSession();
        return true;
    }
    return false;
}

void AuxLinkEngine::handleState(const link::CyclicState &state, link::Image image, int64_t now_us)
{
    const auto good = [&] {
        ++m_counters.good_cycles;
        m_last_good_us = now_us;
        m_have_good = true;
        m_peer_pending = (state.status & link::status_flag::kMailboxPending) != 0U;
    };

    switch (m_phase) {
    case Phase::NewSession:
        good();
        if ((m_prev.flags & link::command_flag::kNewSession) != 0U && m_prev.session == m_session) {
            // The aux has reset its mailbox streams: start the session.
            m_phase = Phase::Hello;
            sendRequest(link::msg::kHelloRequest, 0);
        }
        return;
    case Phase::Running:
        break;
    default:
        good();
        return;
    }

    if (m_target_layout.empty()) {
        good(); // a node without channels runs on the empty image
        return;
    }
    if (image == link::Image::Empty || (state.status & link::status_flag::kUnconfigured) != 0U) {
        lostCycle(); // not switched yet on the aux's side
        return;
    }
    if (state.epoch != m_wire_epoch) {
        lostCycle();
        lostWhileArmed();
        return;
    }
    if ((state.status & link::status_flag::kWatchdogTripped) != 0U && m_prev.arm_gen == m_arm_gen) {
        // Tripped after a command with the current arm generation: frames
        // stopped reaching it (a cut request direction, a stalled loop).
        lostWhileArmed();
    }
    good();
    m_good_since_switch = true;
    const int64_t base_us = m_prev.have_start ? m_prev.start_us : now_us;
    m_fault_mask.store(static_cast<uint16_t>(state.fault_mask & ((1U << m_configure.count) - 1U)),
                       std::memory_order_relaxed);
    for (size_t i = 0; i < m_configure.count; ++i) {
        ChannelReading &reading = m_readings[i];
        reading.fault = (state.fault_mask & (1U << i)) != 0U;
        if (m_wire_layout.at(i) == link::ChannelClass::Encoder) {
            reading.count = state.channels[i].count;
            reading.sample_us = base_us + state.channels[i].sample_offset_us;
        }
        reading.fresh = true;
    }
}

void AuxLinkEngine::handleMailboxFrame(const uint8_t *data, size_t len)
{
    link::FrameHeader header;
    link::Fragment fragment;
    const link::FrameError error =
        link::decodeMailbox(data, len, link::Kind::MailboxReply, m_config.node_id, header, fragment);
    if (error != link::FrameError::None) {
        countFrameError(error);
        return;
    }
    const link::MailboxEndpoint::Counters before = m_mailbox.counters();
    const bool had_message = m_mailbox.hasMessage();
    m_mailbox.incoming(fragment);
    const link::MailboxEndpoint::Counters &after = m_mailbox.counters();
    if (fragment.ack != 0U && fragment.ack != m_last_peer_ack) {
        m_progress = true; // the aux acked more of ours
    }
    m_last_peer_ack = fragment.ack;
    if (fragment.fseq != 0U && !had_message && after.duplicates == before.duplicates &&
        after.out_of_order == before.out_of_order) {
        m_progress = true; // we accepted a fragment of the aux's
    }
}

// ---- The session ----------------------------------------------------------------

void AuxLinkEngine::serviceSession(int64_t now_us)
{
    if (m_mailbox.hasMessage()) {
        handleMessage(now_us);
    }
    if (m_awaiting != 0U) {
        m_stall = m_progress ? 0U : m_stall + 1U;
        if (m_stall >= link::kRequestStallExchanges) {
            m_stall = 0;
            if (m_attempts >= link::kRequestAttempts) {
                restartSession(); // LinkDown: the state is down until HELLO again
            } else {
                ++m_attempts;
                ++m_counters.request_retries;
                // A request still being sent keeps going back on its own; one
                // sent in full whose response never came goes out again.
                if (!m_mailbox.sending()) {
                    (void)m_mailbox.send(m_awaiting, m_request_buf.data(), m_request_len);
                }
            }
        }
    }
    m_progress = false;
}

void AuxLinkEngine::handleMessage(int64_t now_us)
{
    const uint8_t id = m_mailbox.messageId();
    const uint8_t *body = m_mailbox.message();
    const size_t len = m_mailbox.messageBytes();
    const uint8_t request = m_awaiting;
    m_mailbox.release(); // the body stays readable until new fragments arrive

    if (request == 0U) {
        return; // a late answer to a request already answered or given up
    }
    if (id == link::msg::responseTo(request)) {
        m_awaiting = 0;
        m_attempts = 0;
        m_stall = 0;
        switch (request) {
        case link::msg::kHelloRequest:
            handleHello(body, len, now_us);
            break;
        case link::msg::kConfigureRequest:
            handleConfigure(body, len, now_us);
            break;
        case link::msg::kStartRequest:
            handleStart(body, len, now_us);
            break;
        default:
            break;
        }
        return;
    }
    if (id == link::msg::kRejected) {
        link::Rejected rejected;
        if (link::decodeRejected(body, len, rejected) && rejected.request_id == request) {
            m_awaiting = 0;
            refused({refusal::kRejected, static_cast<uint8_t>(rejected.reason), kWholeRequest}, now_us);
        }
        return;
    }
    if (id == link::msg::kUnsupported) {
        uint8_t unsupported = 0;
        if (link::decodeUnsupported(body, len, unsupported) && unsupported == request) {
            m_awaiting = 0;
            refused({refusal::kUnsupported, unsupported, kWholeRequest}, now_us);
        }
    }
}

void AuxLinkEngine::handleHello(const uint8_t *body, size_t len, int64_t now_us)
{
    m_link_version = len > 0U ? body[0] : 0U;
    if (!link::decodeHello(body, len, m_hello)) {
        m_hello_valid = false;
        // decodeHello refuses another link version as malformed: tell the two apart.
        m_version_mismatch = len > 0U && body[0] != link::kVersion;
        hold(now_us);
        return;
    }
    m_hello_valid = true;
    if (m_hello.fw_major != m_config.fw_major || m_hello.fw_minor != m_config.fw_minor ||
        m_hello.fw_patch != m_config.fw_patch) {
        m_version_mismatch = true;
        hold(now_us);
        return;
    }
    m_version_mismatch = false;
    if (m_configure.count == 0U) {
        // Nothing to configure: run on the empty image.
        enterRunning(now_us);
        return;
    }
    if (m_armed) {
        m_phase = Phase::AwaitDisarm; // CONFIGURE only while disarmed
        return;
    }
    sendConfigure();
}

void AuxLinkEngine::handleConfigure(const uint8_t *body, size_t len, int64_t now_us)
{
    link::ConfigureResponse response;
    if (!link::decodeConfigureResponse(body, len, response) || response.epoch != m_pending_epoch ||
        response.count != m_configure.count || m_armed) {
        // A malformed answer, or armed since the CONFIGURE went out (START
        // only while disarmed): the empty image drops what the aux holds.
        hold(now_us);
        return;
    }
    for (size_t i = 0; i < m_configure.count; ++i) {
        m_results[i] = response.results[i];
    }
    if (!response.accepted()) {
        for (size_t i = 0; i < m_configure.count; ++i) {
            if (response.results[i] != link::ConfigResult::Ok) {
                refused({refusal::kChannel, static_cast<uint8_t>(response.results[i]), m_owners[i]}, now_us);
                return;
            }
        }
    }
    const link::StartRequest start{m_pending_epoch};
    const size_t n = link::encodeStartRequest(start, m_request_buf.data(), m_request_buf.size());
    m_phase = Phase::Start;
    sendRequest(link::msg::kStartRequest, n);
}

void AuxLinkEngine::handleStart(const uint8_t *body, size_t len, int64_t now_us)
{
    link::StartResponse response;
    if (!link::decodeStartResponse(body, len, response) || response.epoch != m_pending_epoch || m_armed) {
        // A malformed answer, or armed since the START went out: no switch.
        hold(now_us);
        return;
    }
    if (response.result != link::StartResult::Ok) {
        refused({refusal::kStart, static_cast<uint8_t>(response.result), kWholeRequest}, now_us);
        return;
    }
    m_phase = Phase::SwitchOld;
}

void AuxLinkEngine::sendConfigure()
{
    m_pending_epoch = nextEpoch();
    m_configure.epoch = m_pending_epoch;
    m_configure.timeout_ms = m_effective_ms;
    const size_t n = link::encodeConfigureRequest(m_configure, m_request_buf.data(), m_request_buf.size());
    m_phase = Phase::Configure;
    sendRequest(link::msg::kConfigureRequest, n);
}

void AuxLinkEngine::sendRequest(uint8_t id, size_t len)
{
    // Its body is in m_request_buf, kept for a resend.
    m_request_len = len;
    m_awaiting = id;
    m_attempts = 1;
    m_stall = 0;
    (void)m_mailbox.send(id, m_request_buf.data(), len);
}

void AuxLinkEngine::refused(const Refusal &refusal, int64_t now_us)
{
    m_refusal = refusal;
    m_refusal_pending = true;
    m_last_refusal = static_cast<uint16_t>((refusal.kind << 8U) | refusal.reason);
    hold(now_us);
}

void AuxLinkEngine::enterRunning(int64_t now_us)
{
    m_phase = Phase::Running;
    m_good_since_switch = false;
    m_last_good_us = now_us; // the timeout runs from here
}

void AuxLinkEngine::hold(int64_t now_us)
{
    // Down for a while, on the empty image (an aux that ran a configuration
    // drops it), then a new session.
    m_phase = Phase::Hold;
    m_hold_until_us = now_us + kRetryHoldUs;
    m_wire_layout.clear();
    m_wire_epoch = 0;
    m_mailbox.reset();
    m_last_peer_ack = 0;
    m_awaiting = 0;
    m_good_since_switch = false;
    clearFaults();
}

void AuxLinkEngine::restartSession()
{
    m_phase = Phase::NewSession;
    ++m_session;
    m_wire_layout.clear();
    m_wire_epoch = 0;
    m_mailbox.reset();
    m_last_peer_ack = 0;
    m_awaiting = 0;
    m_attempts = 0;
    m_stall = 0;
    m_progress = false;
    m_good_since_switch = false;
    m_peer_pending = false;
    clearFaults();
}

void AuxLinkEngine::clearFaults()
{
    // A fault the aux reported belongs to its session: with the link down
    // there is no channel to be faulty, only LinkDown.
    m_fault_mask.store(0, std::memory_order_relaxed);
    for (ChannelReading &reading : m_readings) {
        reading.fault = false;
    }
}

uint16_t AuxLinkEngine::nextEpoch()
{
    // Never 0, never the epoch on the wire.
    do {
        ++m_epoch_counter;
    } while (m_epoch_counter == 0U || m_epoch_counter == m_wire_epoch);
    return m_epoch_counter;
}

void AuxLinkEngine::countFrameError(link::FrameError error)
{
    switch (error) {
    case link::FrameError::Crc:
        ++m_counters.crc_errors;
        break;
    case link::FrameError::NodeId:
        ++m_counters.node_id_errors;
        break;
    case link::FrameError::None:
        break;
    default:
        ++m_counters.header_errors;
        break;
    }
}

// ---- State and events -------------------------------------------------------------

LinkState AuxLinkEngine::state() const
{
    switch (m_phase) {
    case Phase::NewSession:
    case Phase::Hold:
        return LinkState::Down;
    case Phase::Hello:
        return LinkState::Hello;
    case Phase::Running:
        return m_target_layout.empty() || m_good_since_switch ? LinkState::Cyclic : LinkState::Configuring;
    default:
        return LinkState::Configuring;
    }
}

bool AuxLinkEngine::takeLinkLost()
{
    const bool lost = m_link_lost;
    m_link_lost = false;
    return lost;
}

bool AuxLinkEngine::takeAuxReset(uint16_t &old_session, uint16_t &new_session)
{
    if (!m_aux_reset) {
        return false;
    }
    m_aux_reset = false;
    old_session = m_reset_old;
    new_session = m_reset_new;
    return true;
}

bool AuxLinkEngine::takeRefusal(Refusal &refusal)
{
    if (!m_refusal_pending) {
        return false;
    }
    m_refusal_pending = false;
    refusal = m_refusal;
    return true;
}

uint32_t AuxLinkEngine::replyAgeUs(int64_t now_us) const
{
    if (!m_have_good) {
        return std::numeric_limits<uint32_t>::max();
    }
    const int64_t age = now_us - m_last_good_us;
    if (age <= 0) {
        return 0;
    }
    return age >= static_cast<int64_t>(std::numeric_limits<uint32_t>::max()) ? std::numeric_limits<uint32_t>::max()
                                                                             : static_cast<uint32_t>(age);
}

} // namespace mod_aux_link
