#pragma once

/// Mailbox exchanges (docs/protocol/aux-link.md): fixed 32-byte frames that
/// carry one fragment of a mailbox message each way, and the windowed
/// endpoint each side runs over them.
///
/// Fragment payload (26 bytes):
///
///     FSEQ u8 | ACK u8 | MSG_ID u8 | INDEX u8 (bit7 last) | LEN u8 | DATA[21]
///
/// - FSEQ numbers fragments 1..255 (wrapping, never 0); 0 means the frame
///   carries no fragment and only its ACK counts.
/// - ACK is the FSEQ of the last fragment the sender accepted from its peer,
///   in order (0 = none yet). It acks every fragment up to that one.
/// - Every fragment but the last carries exactly 21 data bytes; data past
///   LEN is zero.
/// - Replies are prepared one mailbox exchange ahead, so an ack always
///   arrives one exchange late. Each direction therefore keeps a **window of
///   two** fragments in flight (go-back-2): one fragment per mailbox exchange
///   without loss, and no duplicates unless a frame was lost.

#include <array>
#include <cstddef>
#include <cstdint>

#include "drivelink/protocol/aux_link/frame.hpp"

namespace drivelink::protocol::aux_link {

/// Every mailbox frame, both ways, is this long: a constant of the link
/// version, so HELLO can travel before any configuration.
inline constexpr size_t kMailboxFrameBytes = 32;
inline constexpr size_t kMailboxPayloadBytes = kMailboxFrameBytes - kFrameOverhead; // 26
inline constexpr size_t kFragmentHeaderBytes = 5;
inline constexpr size_t kFragmentDataBytes = kMailboxPayloadBytes - kFragmentHeaderBytes; // 21

/// Largest mailbox message body.
inline constexpr size_t kMaxMessageBytes = 1024;
inline constexpr size_t kMaxFragments = (kMaxMessageBytes + kFragmentDataBytes - 1U) / kFragmentDataBytes; // 49
inline constexpr uint8_t kLastFragment = 0x80;

/// Fragments in flight per direction.
inline constexpr size_t kMailboxWindow = 2;

struct Fragment {
    uint8_t fseq = 0;    ///< 0: no fragment
    uint8_t ack = 0;     ///< the peer's last FSEQ accepted in order
    uint8_t msg_id = 0;  ///< nonzero when fseq is nonzero
    uint8_t index = 0;   ///< fragment index within the message
    bool last = false;   ///< the message's last fragment
    uint8_t len = 0;     ///< data bytes used
    std::array<uint8_t, kFragmentDataBytes> data{};
};

/// The FSEQ after `fseq`: 1..255, wrapping past 0.
constexpr uint8_t nextFseq(uint8_t fseq) { return static_cast<uint8_t>(fseq >= 255U ? 1U : fseq + 1U); }

/// True if the fragment keeps the rules above (decodeMailbox rejects the rest).
bool fragmentValid(const Fragment &fragment);

/// Encode a mailbox frame. `kind` must be MailboxRequest or MailboxReply.
/// @return kMailboxFrameBytes, or 0 (nothing useful written) for a small
///         buffer, a cyclic kind or an invalid fragment.
size_t encodeMailbox(uint8_t *out, size_t capacity, const FrameHeader &header, const Fragment &fragment);

/// Decode a mailbox frame of kind `expected` for `node_id`. Malformed: a
/// fragment that breaks the rules above. On failure `header` and `fragment`
/// are unchanged.
FrameError decodeMailbox(const uint8_t *data, size_t len, Kind expected, uint8_t node_id, FrameHeader &header,
                         Fragment &fragment);

/// One side of the mailbox stream: sends one message at a time as fragments
/// with a window of two, and reassembles the peer's messages in order. No
/// allocation; about 2.1 KiB.
///
/// Call outgoing() exactly once per mailbox exchange, for the fragment that
/// exchange carries (the aux: when it prepares that exchange's reply, even if
/// the previous request was lost), and incoming() with each fragment that
/// arrives in a valid frame. The go-back timing counts outgoing() calls.
class MailboxEndpoint {
public:
    struct Counters {
        uint32_t duplicates = 0;   ///< fragments received again (a frame was lost)
        uint32_t out_of_order = 0; ///< fragments past a gap (or mid-message after a reset), ignored
        uint32_t dropped = 0;      ///< messages lost: an index out of order or an overflow
    };

    /// Queue a message. False (no change) while another is still being sent,
    /// for msg_id 0, or for a body over kMaxMessageBytes.
    bool send(uint8_t msg_id, const uint8_t *data, size_t len);

    /// A message is queued and not yet acked in full.
    bool sending() const { return m_tx_active; }

    /// This side needs a mailbox exchange: it is sending, or owes an ack.
    bool wantsExchange() const { return m_tx_active || m_ack_owed; }

    /// The fragment for this mailbox exchange, with the current ack: the next
    /// unsent fragment in the window; with the window full or the message all
    /// sent, nothing until the oldest unacked fragment's ack is due (two
    /// exchanges after it was sent), then that fragment again (go back). Each
    /// go-back without progress waits one exchange longer, up to three more.
    Fragment outgoing();

    /// Handle the peer's fragment. Takes the ack first, then the data.
    void incoming(const Fragment &fragment);

    /// A complete message from the peer is waiting. While it waits, new
    /// fragments are neither accepted nor acked, so the peer holds them.
    bool hasMessage() const { return m_rx_complete; }
    uint8_t messageId() const { return m_rx_id; }
    const uint8_t *message() const { return m_rx.data(); }
    size_t messageBytes() const { return m_rx_len; }
    /// Free the received message.
    void release() { m_rx_complete = false; }

    /// Forget both directions: either side started a new session. After a
    /// reset the receiver accepts a message's first fragment with any FSEQ.
    /// The FSEQ counter is kept on purpose: a sender that keeps counting does
    /// not repeat the FSEQ its peer saw last. Counters stay too.
    void reset();

    const Counters &counters() const { return m_counters; }

private:
    size_t fragmentCount() const;
    uint8_t fseqOf(size_t index) const;

    // Sending: fragments [m_base, m_next) are in flight, m_high is one past
    // the highest index sent so far, m_base_fseq is the FSEQ of m_base.
    std::array<uint8_t, kMaxMessageBytes> m_tx{};
    size_t m_tx_len = 0;
    size_t m_base = 0;
    size_t m_next = 0;
    size_t m_high = 0;
    uint8_t m_tx_id = 0;
    uint8_t m_base_fseq = 0;
    uint8_t m_fseq_counter = 0;
    bool m_tx_active = false;
    static constexpr uint32_t kMaxBackoff = 3;
    uint32_t m_backoff = 0; ///< extra exchanges to wait before the next go-back
    uint32_t m_calls = 0;
    std::array<uint32_t, kMailboxWindow> m_sent_call{}; ///< by index % 2: the outgoing() call that last sent it

    // Receiving.
    std::array<uint8_t, kMaxMessageBytes> m_rx{};
    size_t m_rx_len = 0;
    size_t m_rx_next_index = 0;
    uint8_t m_rx_id = 0;
    uint8_t m_last_fseq = 0; ///< the last FSEQ accepted
    uint8_t m_prev_fseq = 0; ///< the one before it
    bool m_synced = false;   ///< a fragment was accepted since the last reset
    bool m_rx_partial = false;
    bool m_rx_complete = false;
    bool m_ack_owed = false;

    Counters m_counters;
};

} // namespace drivelink::protocol::aux_link
