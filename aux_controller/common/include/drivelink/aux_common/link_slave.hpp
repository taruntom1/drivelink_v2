#pragma once

/// The aux controller link slave (design §5, §6.1, §7; docs/protocol/aux-link.md):
///
/// Passive, target-independent state machine driven by a target's transport
/// driver (SPI/I2C via `onTransfer`, or separate-frame transports via
/// `onCyclic` / `onMailbox`) and a periodic timer (`poll`).
///
/// - **Replies prepared ahead.** `init()` prepares the initial empty cyclic
///   reply; every exchange rebuilds the next cyclic reply (and packs the next
///   mailbox reply when the valid command set `kMailboxFollows`). `poll()`
///   rebuilds the cyclic reply if the watchdog trips between exchanges.
/// - **Deferred wire-layout switch at START.** On `START` (`Ok`), channels open
///   immediately (outputs off, watchdog running), while replies keep the
///   previous wire layout (`L_old`) so `StartResponse` rides at `L_old` until
///   DriveLink switches. `preparedReply().rx_capacity` covers `max(L_old,
///   L_new) + 32` so SPI DMA never truncates the first `cmd(L_new)`. As soon
///   as a valid command matches `L_new` and `new_epoch`, the wire layout
///   switches to `L_new`. A `START` for the epoch already started (pending or
///   running) with no newer `CONFIGURE` is idempotent `Ok`.
/// - **Safety rules** live in `ChannelBank` (watchdog latch, force bits,
///   reversal rule, driver enable, outputs off until commanded). Only a valid
///   command for the wire or started epoch, or the empty image, feeds the
///   watchdog; a wrong-epoch command does not. `CONFIGURE` and `START` are
///   refused with `REJECTED` (`WrongState`) while any motor channel is
///   released, and `CONFIGURE` also for an epoch that is running or started.
///   A started configuration is dropped (channels closed, watchdog latch
///   cleared) on any command with `kNewSession`, or on an empty command once
///   a configured wire layout has run: both mean DriveLink rebooted.
///
/// Pure C++20, no allocation, bounded work, small stack footprint. Calls
/// that can apply or drop a configuration (`onTransfer`, `onCyclic`,
/// `onMailbox`) open and close channels through `Hal`, so a target runs them
/// where its `Hal` open/close calls are allowed (a task on ESP-IDF); `poll()`
/// and `preparedReply()` only write outputs and may run in an interrupt. One
/// context calls the object at a time, and `now` should not go backwards
/// between calls (a slightly older `now` is tolerated: see time.hpp).

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

#include "drivelink/aux_common/board.hpp"
#include "drivelink/aux_common/channel_bank.hpp"
#include "drivelink/aux_common/configure_check.hpp"
#include "drivelink/aux_common/hal.hpp"
#include "drivelink/aux_common/time.hpp"
#include "drivelink/aux_common/transfer.hpp"
#include "drivelink/protocol/aux_link/channels.hpp"
#include "drivelink/protocol/aux_link/cyclic.hpp"
#include "drivelink/protocol/aux_link/frame.hpp"
#include "drivelink/protocol/aux_link/mailbox.hpp"
#include "drivelink/protocol/aux_link/session.hpp"

namespace drivelink::aux_common {

/// Build and boot identity the slave reports in HELLO and cyclic state.
struct SlaveIdentity {
    uint16_t fw_major = 0;
    uint16_t fw_minor = 0;
    uint16_t fw_patch = 0;
    uint32_t build_id = 0;
    link::McuKind mcu = link::McuKind::Esp32s3;
    uint8_t unique_id_len = 0;
    std::array<uint8_t, link::kMaxUniqueIdBytes> unique_id{};
    /// Must change on every aux boot (DriveLink detects an aux reset by it).
    uint16_t session_id = 1;
    /// The longest cyclic frames the target's transport handles, reported in
    /// HELLO and enforced at CONFIGURE (13..77 and 13..141; init() refuses
    /// others with BoardError::FrameLimits).
    uint16_t max_command_bytes = static_cast<uint16_t>(link::kMaxCommandFrameBytes);
    uint16_t max_state_bytes = static_cast<uint16_t>(link::kMaxStateFrameBytes);
};

/// Local diagnostics beyond the eight wire `link::Counters`.
struct SlaveStats {
    uint32_t unexpected_packed = 0;    ///< packed transfer arrived when not announced
    uint32_t mailbox_out_of_order = 0; ///< mailbox fragments past a gap or mid-message after reset
    uint32_t mailbox_dropped = 0;      ///< mailbox partial messages dropped
};

class LinkSlave {
public:
    LinkSlave(const Board &board, const SlaveIdentity &identity, Hal &hal);

    LinkSlave(const LinkSlave &) = delete;
    LinkSlave &operator=(const LinkSlave &) = delete;

    /// Validate `board` and the identity's frame limits, read the address
    /// straps once, reset state (every counter restarts) and build the
    /// initial empty cyclic reply. Refuses to become ready on an error.
    BoardError init(TimeUs now);

    bool ready() const { return m_ready; }
    uint8_t nodeId() const { return m_node_id; }
    const Board &board() const { return m_board; }
    uint16_t activeEpoch() const { return m_active_epoch; }
    const link::Layout &activeLayout() const { return m_active_layout; }
    const link::Layout &wireLayout() const { return m_wire_layout; }
    uint16_t wireEpoch() const { return m_wire_epoch; }
    bool pendingLayoutSwitch() const { return m_pending_switch; }
    const ChannelBank &channels() const { return m_bank; }

    /// The eight wire counters (includes live mailbox duplicates and watchdog
    /// trips).
    link::Counters counters() const;
    /// Local diagnostic counts not on the wire.
    SlaveStats stats() const;

    /// Handle one completed SPI or I2C transfer (cyclic request, plus packed
    /// mailbox request when announced one tick ahead) and prepare the next
    /// reply. `exchange_start` is when this exchange began on the wire
    /// (`have_start` false if unavailable, giving sample_offset_us 0).
    void onTransfer(std::span<const uint8_t> rx, TimeUs exchange_start, bool have_start, TimeUs now);

    /// Separate-frame entry points for transports that do not pack mailbox
    /// frames into the cyclic transfer (future UART / CAN).
    void onCyclic(std::span<const uint8_t> rx, TimeUs exchange_start, bool have_start, TimeUs now);
    void onMailbox(std::span<const uint8_t> rx, TimeUs now);

    /// Poll the watchdog, due reversals and control ticks. A watchdog, fault
    /// or mailbox completion can require reloading the prepared reply.
    bool poll(TimeUs now);

    /// Framed TX bytes and needed RX capacity for SPI/I2C targets. The storage
    /// behind `tx` is zero from `tx.size()` up to `rx_capacity`.
    PreparedReply preparedReply() const;

    /// Unframed cyclic and mailbox reply frames (for separate-frame
    /// transports).
    std::span<const uint8_t> cyclicReply() const { return {m_cyc_reply.data(), m_cyc_reply_len}; }
    std::span<const uint8_t> mailboxReply() const { return {m_mbx_reply.data(), m_mbx_reply_len}; }

private:
    struct CyclicOutcome {
        bool valid = false;
        bool next_packed = false;
        bool reset_mailbox = false;
        link::Layout matched_layout;
    };

    CyclicOutcome processCyclic(std::span<const uint8_t> rx, TimeUs now);
    void processMailbox(std::span<const uint8_t> rx, TimeUs now);
    void dispatchMailbox(TimeUs now);
    void handleHello();
    void handleConfigure(const uint8_t *body, size_t len);
    void handleStart(const uint8_t *body, size_t len, TimeUs now);
    void handleControlRequest(uint8_t id, const uint8_t *body, size_t len);
    void acknowledgeControl(uint8_t id, const link::ClosedLoopAddress &address);
    bool serviceControl(TimeUs now);
    bool haveStagedParams() const;
    void handleCounters();
    void sendRejected(uint8_t request_id, link::RejectReason reason);
    void sendUnsupported(uint8_t request_id);
    void dropConfig();
    void buildCyclicReply(TimeUs now);
    void buildMailboxReply();
    void encodeIdleMailboxReply();
    void rebuildPreparedTransfer();

    Board m_board;
    SlaveIdentity m_identity;
    Hal &m_hal;
    ChannelBank m_bank;
    link::MailboxEndpoint m_mailbox;

    bool m_ready = false;
    uint8_t m_node_id = 0;

    // Active configuration (channels open in m_bank) vs wire layout used for
    // cyclic replies (deferred across START until the first cmd(L_new) arrives).
    link::Layout m_active_layout;
    uint16_t m_active_epoch = 0;
    link::Layout m_wire_layout;
    uint16_t m_wire_epoch = 0;
    bool m_pending_switch = false;

    Plan m_staged_plan;
    bool m_has_staged_plan = false;
    std::array<link::ClosedLoopParams, link::kMaxChannels> m_staged_params{};
    uint16_t m_staged_param_mask = 0;

    // The peer has one request in flight. Remember the last completion of
    // each kind per channel so a retransmission has no second effect.
    std::array<link::ClosedLoopAddress, link::kMaxChannels> m_completed_params{};
    std::array<link::ClosedLoopAddress, link::kMaxChannels> m_completed_resets{};
    link::ClosedLoopParams m_control_request;
    uint8_t m_control_id = 0;

    // Sequence numbers of the last valid request of each kind.
    uint8_t m_last_cyc_seq = 0;
    uint8_t m_last_mbx_seq = 0;

    // Previous cyclic exchange start time (for sample_offset_us).
    TimeUs m_prev_cyclic_start = 0;
    bool m_have_prev_cyclic_start = false;

    // Whether the currently prepared transfer packs a mailbox reply.
    bool m_expect_packed = false;

    // Counters and diagnostics. The mailbox endpoint and the watchdog keep
    // their own counts across init(); these baselines restart them.
    link::Counters m_counters;
    uint32_t m_unexpected_packed = 0;
    link::MailboxEndpoint::Counters m_mailbox_base;
    uint32_t m_trips_base = 0;

    // Prepared reply buffers.
    std::array<uint8_t, link::kMaxStateFrameBytes> m_cyc_reply{};
    size_t m_cyc_reply_len = 0;
    std::array<uint8_t, link::kMailboxFrameBytes> m_mbx_reply{};
    size_t m_mbx_reply_len = 0;
    std::array<uint8_t, kMaxTransferBytes> m_tx_buf{};
    size_t m_tx_len = 0;
    size_t m_rx_capacity = 0;

    // Scratch buffers kept off the stack for bounded ISR/task stack usage.
    std::array<uint8_t, link::kMaxMessageBytes> m_resp_buf{};
    link::Hello m_scratch_hello;
    link::ConfigureRequest m_scratch_configure;
    Plan m_scratch_plan;
    hwcaps::LayoutChecker m_checker;
};

} // namespace drivelink::aux_common
