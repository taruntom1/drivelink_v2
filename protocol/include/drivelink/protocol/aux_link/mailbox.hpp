#pragma once

/// Mailbox exchanges (docs/protocol/aux-link.md): fixed 32-byte frames that
/// carry one fragment of a mailbox message each way, and the stop-and-wait
/// endpoint each side runs over them.
///
/// Fragment payload (26 bytes):
///
///     FSEQ u8 | ACK u8 | MSG_ID u8 | INDEX u8 (bit7 last) | LEN u8 | DATA[21]
///
/// - FSEQ numbers fragments 1..255 (wrapping, never 0); 0 means the frame
///   carries no fragment and only its ACK counts.
/// - ACK is the FSEQ of the last fragment the sender accepted from its peer
///   (0 = none yet).
/// - Every fragment but the last carries exactly 21 data bytes; data past
///   LEN is zero.
/// - The transport runs one exchange at a time and never reorders frames, so
///   stop-and-wait needs no window: a sender repeats its fragment until it is
///   acked, and a receiver drops duplicates and acks them again.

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

struct Fragment {
    uint8_t fseq = 0;    ///< 0: no fragment
    uint8_t ack = 0;     ///< the peer's last accepted FSEQ
    uint8_t msg_id = 0;  ///< nonzero when fseq is nonzero
    uint8_t index = 0;   ///< fragment index within the message
    bool last = false;   ///< the message's last fragment
    uint8_t len = 0;     ///< data bytes used
    std::array<uint8_t, kFragmentDataBytes> data{};
};

/// True if the fragment keeps the rules above (decodeMailbox rejects the rest).
bool fragmentValid(const Fragment &fragment);

/// Encode a mailbox frame. `kind` must be MailboxRequest or MailboxReply.
/// @return kMailboxFrameBytes, or 0 (nothing useful written) for a small
///         buffer, a cyclic kind or an invalid fragment.
size_t encodeMailbox(uint8_t *out, size_t capacity, const FrameHeader &header, const Fragment &fragment);

/// Decode a mailbox frame of kind `expected`. Malformed: a fragment that
/// breaks the rules above. On failure `header` and `fragment` are unchanged.
FrameError decodeMailbox(const uint8_t *data, size_t len, Kind expected, FrameHeader &header, Fragment &fragment);

/// One side of the mailbox stream: sends one message at a time as fragments
/// and reassembles the peer's messages. No allocation; about 2 KiB.
///
/// Per mailbox exchange the owner calls outgoing() for the fragment to send,
/// and incoming() with each fragment that arrives in a valid frame.
class MailboxEndpoint {
public:
    struct Counters {
        uint32_t duplicates = 0; ///< fragments received again (their ack was lost)
        uint32_t dropped = 0;    ///< messages lost to an out-of-order fragment or a full receiver
    };

    /// Queue a message. False (no change) while another is still being sent,
    /// for msg_id 0, or for a body over kMaxMessageBytes.
    bool send(uint8_t msg_id, const uint8_t *data, size_t len);

    /// A message is queued and not yet acked in full.
    bool sending() const { return m_tx_active; }

    /// This side needs a mailbox exchange: it is sending, or owes an ack.
    bool wantsExchange() const { return m_tx_active || m_ack_owed; }

    /// The fragment for the next mailbox frame: the unacked fragment
    /// (repeated until acked) or an empty one, with the current ack.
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

    /// Forget both directions: the peer restarted its session. Counters stay.
    void reset();

    const Counters &counters() const { return m_counters; }

private:
    uint8_t nextFseq();

    std::array<uint8_t, kMaxMessageBytes> m_tx{};
    size_t m_tx_len = 0;
    size_t m_tx_index = 0;
    uint8_t m_tx_id = 0;
    uint8_t m_tx_fseq = 0;
    uint8_t m_fseq_counter = 0;
    bool m_tx_active = false;

    std::array<uint8_t, kMaxMessageBytes> m_rx{};
    size_t m_rx_len = 0;
    size_t m_rx_next_index = 0;
    uint8_t m_rx_id = 0;
    uint8_t m_last_fseq = 0;
    bool m_rx_partial = false;
    bool m_rx_complete = false;
    bool m_ack_owed = false;

    Counters m_counters;
};

} // namespace drivelink::protocol::aux_link
