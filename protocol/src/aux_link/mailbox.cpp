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

FrameError decodeMailbox(const uint8_t *data, size_t len, Kind expected, FrameHeader &header, Fragment &fragment)
{
    if (expected != Kind::MailboxRequest && expected != Kind::MailboxReply) {
        return FrameError::Kind;
    }
    FrameHeader h;
    const FrameError error = checkFrame(data, len, kMailboxPayloadBytes, expected, h);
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

uint8_t MailboxEndpoint::nextFseq()
{
    m_fseq_counter = static_cast<uint8_t>(m_fseq_counter == 255U ? 1U : m_fseq_counter + 1U);
    return m_fseq_counter;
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
    m_tx_index = 0;
    m_tx_fseq = nextFseq();
    m_tx_active = true;
    return true;
}

Fragment MailboxEndpoint::outgoing()
{
    Fragment f;
    f.ack = m_last_fseq;
    m_ack_owed = false;
    if (!m_tx_active) {
        return f;
    }
    const size_t offset = m_tx_index * kFragmentDataBytes;
    const size_t left = m_tx_len - offset;
    f.fseq = m_tx_fseq;
    f.msg_id = m_tx_id;
    f.index = static_cast<uint8_t>(m_tx_index);
    f.last = left <= kFragmentDataBytes;
    f.len = static_cast<uint8_t>(f.last ? left : kFragmentDataBytes);
    if (f.len > 0U) {
        std::memcpy(f.data.data(), &m_tx[offset], f.len);
    }
    return f;
}

void MailboxEndpoint::incoming(const Fragment &f)
{
    if (m_tx_active && f.ack == m_tx_fseq) {
        if ((m_tx_index + 1U) * kFragmentDataBytes >= m_tx_len) {
            m_tx_active = false;
        } else {
            ++m_tx_index;
            m_tx_fseq = nextFseq();
        }
    }
    if (f.fseq == 0U) {
        return;
    }
    if (f.fseq == m_last_fseq) {
        ++m_counters.duplicates;
        m_ack_owed = true;
        return;
    }
    if (m_rx_complete) {
        return; // the owner has not taken the last message: hold the peer back
    }
    m_last_fseq = f.fseq;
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
    m_tx_index = 0;
    m_tx_fseq = 0;
    m_rx_len = 0;
    m_rx_next_index = 0;
    m_rx_id = 0;
    m_last_fseq = 0;
    m_rx_partial = false;
    m_rx_complete = false;
    m_ack_owed = false;
}

} // namespace drivelink::protocol::aux_link
