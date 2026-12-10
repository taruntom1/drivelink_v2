#include "drivelink/protocol/aux_link/mailbox.hpp"

#include <cstring>

namespace drivelink::protocol::aux_link {

bool fragmentValid(const Fragment &f)
{
    if (f.len > kFragmentDataBytes) {
        return false;
    }
    for (size_t i = f.len; i < kFragmentDataBytes; ++i) {
        if (f.data[i] != 0U) {
            return false;
        }
    }
    if (f.fseq == 0U) {
        return f.msg_id == 0U && f.index == 0U && !f.last && f.len == 0U;
    }
    return f.msg_id != 0U && f.index < kMaxFragments && (f.last || f.len == kFragmentDataBytes);
}

size_t encodeMailbox(uint8_t *out, size_t capacity, const FrameHeader &header, const Fragment &fragment)
{
    if (out == nullptr || capacity < kMailboxFrameBytes || !fragmentValid(fragment) ||
        (header.kind != Kind::MailboxRequest && header.kind != Kind::MailboxReply)) {
        return 0;
    }
    uint8_t *p = &out[kHeaderBytes];
    p[0] = fragment.fseq;
    p[1] = fragment.ack;
    p[2] = fragment.msg_id;
    p[3] = static_cast<uint8_t>(fragment.index | (fragment.last ? kLastFragment : 0U));
    p[4] = fragment.len;
    std::memcpy(&p[kFragmentHeaderBytes], fragment.data.data(), kFragmentDataBytes);
    return sealFrame(out, capacity, header, kMailboxPayloadBytes);
}

FrameError decodeMailbox(const uint8_t *data, size_t len, Kind expected, uint8_t node_id, FrameHeader &header,
                         Fragment &fragment)
{
    if (expected != Kind::MailboxRequest && expected != Kind::MailboxReply) {
        return FrameError::Kind;
    }
    FrameHeader h;
    const FrameError error = checkFrame(data, len, kMailboxPayloadBytes, expected, node_id, h);
    if (error != FrameError::None) {
        return error;
    }
    const uint8_t *p = &data[kHeaderBytes];
    Fragment f;
    f.fseq = p[0];
    f.ack = p[1];
    f.msg_id = p[2];
    f.index = static_cast<uint8_t>(p[3] & ~kLastFragment);
    f.last = (p[3] & kLastFragment) != 0U;
    f.len = p[4];
    std::memcpy(f.data.data(), &p[kFragmentHeaderBytes], kFragmentDataBytes);
    if (!fragmentValid(f)) {
        return FrameError::Malformed;
    }
    header = h;
    fragment = f;
    return FrameError::None;
}

size_t MailboxEndpoint::fragmentCount() const
{
    return m_tx_len == 0U ? 1U : (m_tx_len + kFragmentDataBytes - 1U) / kFragmentDataBytes;
}

uint8_t MailboxEndpoint::fseqOf(size_t index) const
{
    uint8_t fseq = m_base_fseq;
    for (size_t i = m_base; i < index; ++i) {
        fseq = nextFseq(fseq);
    }
    return fseq;
}

bool MailboxEndpoint::send(uint8_t msg_id, const uint8_t *data, size_t len)
{
    if (m_tx_active || msg_id == 0U || len > kMaxMessageBytes || (data == nullptr && len > 0U)) {
        return false;
    }
    if (len > 0U) {
        std::memcpy(m_tx.data(), data, len);
    }
    m_tx_len = len;
    m_tx_id = msg_id;
    m_base = 0;
    m_next = 0;
    m_high = 0;
    m_base_fseq = nextFseq(m_fseq_counter);
    m_backoff = 0;
    m_tx_active = true;
    return true;
}

Fragment MailboxEndpoint::outgoing()
{
    ++m_calls;
    Fragment f;
    f.ack = m_last_fseq;
    m_ack_owed = false;
    if (!m_tx_active) {
        return f;
    }
    const size_t count = fragmentCount();
    const size_t limit = (m_base + kMailboxWindow < count) ? m_base + kMailboxWindow : count;
    size_t index = 0;
    if (m_next < limit) {
        index = m_next;
    } else if (m_calls - m_sent_call[m_base % kMailboxWindow] >= 2U + m_backoff) {
        // The base's ack should have come by now: go back. Each go-back
        // without progress waits one exchange longer, so a periodic loss
        // pattern can't hit every resend.
        index = m_base;
        if (m_backoff < kMaxBackoff) {
            ++m_backoff;
        }
    } else {
        return f; // its ack is still on the way
    }
    const size_t offset = index * kFragmentDataBytes;
    const size_t left = m_tx_len - offset;
    f.fseq = fseqOf(index);
    f.msg_id = m_tx_id;
    f.index = static_cast<uint8_t>(index);
    f.last = index + 1U == count;
    f.len = static_cast<uint8_t>(f.last ? left : kFragmentDataBytes);
    if (f.len > 0U) {
        std::memcpy(f.data.data(), &m_tx[offset], f.len);
    }
    m_sent_call[index % kMailboxWindow] = m_calls;
    m_next = index + 1U;
    if (index >= m_high) {
        m_high = index + 1U;
        m_fseq_counter = f.fseq;
    }
    return f;
}

void MailboxEndpoint::incoming(const Fragment &f)
{
    if (m_tx_active && f.ack != 0U) {
        size_t advance = 0;
        for (size_t k = 0; k < kMailboxWindow; ++k) {
            if (m_base + k < m_high && f.ack == fseqOf(m_base + k)) {
                advance = k + 1U;
            }
        }
        if (advance > 0U) {
            m_backoff = 0;
            m_base_fseq = fseqOf(m_base + advance);
            m_base += advance;
            if (m_next < m_base) {
                m_next = m_base;
            }
            if (m_base >= fragmentCount()) {
                m_tx_active = false;
            }
        }
    }
    if (f.fseq == 0U) {
        return;
    }
    if (m_synced && (f.fseq == m_last_fseq || f.fseq == m_prev_fseq)) {
        ++m_counters.duplicates;
        m_ack_owed = true;
        return;
    }
    if (m_rx_complete) {
        return; // the owner has not taken the last message: hold the peer back
    }
    if (m_synced ? f.fseq != nextFseq(m_last_fseq) : f.index != 0U) {
        // Past a lost fragment, or (after a reset) not a message's first
        // fragment: ignore it and keep the ack, so the sender goes back.
        // Acking it would ack the lost one too.
        ++m_counters.out_of_order;
        m_ack_owed = true;
        return;
    }
    m_prev_fseq = m_last_fseq;
    m_last_fseq = f.fseq;
    m_synced = true;
    m_ack_owed = true;
    if (f.index == 0U) {
        if (m_rx_partial) {
            ++m_counters.dropped;
        }
        m_rx_id = f.msg_id;
        m_rx_len = 0;
        m_rx_next_index = 0;
        m_rx_partial = true;
    } else if (!m_rx_partial || f.index != m_rx_next_index || f.msg_id != m_rx_id) {
        if (m_rx_partial) {
            ++m_counters.dropped;
        }
        m_rx_partial = false;
        return;
    }
    if (f.len > kFragmentDataBytes || m_rx_len + f.len > kMaxMessageBytes) {
        ++m_counters.dropped;
        m_rx_partial = false;
        return;
    }
    if (f.len > 0U) {
        std::memcpy(&m_rx[m_rx_len], f.data.data(), f.len);
    }
    m_rx_len += f.len;
    ++m_rx_next_index;
    if (f.last) {
        m_rx_partial = false;
        m_rx_complete = true;
    }
}

void MailboxEndpoint::reset()
{
    m_tx_active = false;
    m_tx_len = 0;
    m_base = 0;
    m_next = 0;
    m_high = 0;
    m_base_fseq = 0;
    m_backoff = 0;
    m_rx_len = 0;
    m_rx_next_index = 0;
    m_rx_id = 0;
    m_last_fseq = 0;
    m_prev_fseq = 0;
    m_synced = false;
    m_rx_partial = false;
    m_rx_complete = false;
    m_ack_owed = false;
}

} // namespace drivelink::protocol::aux_link
