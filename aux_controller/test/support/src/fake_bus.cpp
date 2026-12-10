#include "aux_test/fake_bus.hpp"

#include <algorithm>

namespace aux_test {

namespace {

void corruptByte(std::vector<uint8_t> &buf, size_t index, uint8_t mask)
{
    if (buf.empty()) {
        return;
    }
    const size_t pos = (index == BusFault::kLastByte) ? (buf.size() - 1U) : index;
    if (pos < buf.size()) {
        buf[pos] ^= mask;
    }
}

bool matchesNode(const BusFault &f, uint8_t node_id)
{
    return f.kind != BusFault::Kind::None && (f.target_node == BusFault::kAnyNode || f.target_node == node_id);
}

} // namespace

FakeBus::FakeBus(link::Transport transport, TimeUs start_time) : m_transport(transport), m_clock(start_time) {}

bool FakeBus::attach(LinkSlave &slave)
{
    if (!slave.ready() || slave.board().transport != m_transport || findSlave(slave.nodeId()) != nullptr) {
        return false;
    }
    m_slaves.push_back(&slave);
    return true;
}

bool FakeBus::detach(uint8_t node_id)
{
    const auto it = std::find_if(m_slaves.begin(), m_slaves.end(),
                                 [node_id](const LinkSlave *s) { return s->nodeId() == node_id; });
    if (it == m_slaves.end()) {
        return false;
    }
    m_slaves.erase(it);
    return true;
}

void FakeBus::clear() { m_slaves.clear(); }

size_t FakeBus::pollSlaves()
{
    size_t changed = 0;
    for (LinkSlave *s : m_slaves) {
        if (s->poll(m_clock)) {
            ++changed;
        }
    }
    return changed;
}

void FakeBus::advanceAndPoll(uint32_t total_us, uint32_t step_us)
{
    if (step_us == 0U) {
        step_us = total_us == 0U ? 1U : total_us;
    }
    uint32_t remaining = total_us;
    while (remaining > 0U) {
        const uint32_t dt = remaining < step_us ? remaining : step_us;
        m_clock += dt;
        remaining -= dt;
        (void)pollSlaves();
    }
}

LinkSlave *FakeBus::findSlave(uint8_t node_id)
{
    for (LinkSlave *s : m_slaves) {
        if (s->nodeId() == node_id) {
            return s;
        }
    }
    return nullptr;
}

BusFault FakeBus::takeFault(uint8_t node_id)
{
    for (auto it = m_oneshot.begin(); it != m_oneshot.end(); ++it) {
        if (matchesNode(*it, node_id)) {
            const BusFault f = *it;
            m_oneshot.erase(it);
            return f;
        }
    }
    if (matchesNode(m_persistent, node_id)) {
        return m_persistent;
    }
    return BusFault{};
}

TransferResult FakeBus::transfer(uint8_t node_id, std::span<const uint8_t> master_tx, size_t master_rx_len)
{
    ++m_transfers;
    TransferResult res;
    res.exchange_start = m_clock;
    const BusFault fault = takeFault(node_id);

    const bool is_spi = (m_transport == link::Transport::Spi);
    const size_t rx_len = (is_spi && master_rx_len == 0U) ? master_tx.size() : master_rx_len;

    if (!is_spi && fault.kind == BusFault::Kind::StuckBus) {
        res.status = BusStatus::BusStuck;
        return res;
    }

    LinkSlave *slave = findSlave(node_id);
    if (slave == nullptr || (!is_spi && fault.kind == BusFault::Kind::Nack) || fault.kind == BusFault::Kind::DropBoth) {
        if (is_spi) {
            res.status = BusStatus::Ok;
            res.rx.assign(rx_len, 0x00);
        } else {
            res.status = BusStatus::Nack;
        }
        return res;
    }

    // Replies are prepared before the exchange starts.
    const PreparedReply prep = slave->preparedReply();

    // Build master's received reply bytes.
    const uint8_t idle_fill = is_spi ? 0x00U : 0xFFU;
    size_t actual_rx_len = rx_len;
    if (!is_spi && fault.kind == BusFault::Kind::PartialRead && fault.byte_index < actual_rx_len) {
        actual_rx_len = fault.byte_index;
    }
    res.rx.assign(actual_rx_len, idle_fill);
    // SPI: the driver clocks the reply storage up to rx_capacity (LinkSlave
    // keeps it zero past tx.size(), so a stale frame there would show), then
    // idle zeros. I2C: the reply, then 0xFF filler.
    const size_t tx_avail = (is_spi && prep.rx_capacity > prep.tx.size()) ? prep.rx_capacity : prep.tx.size();
    const size_t copy_tx = actual_rx_len < tx_avail ? actual_rx_len : tx_avail;
    if (copy_tx > 0U) {
        std::copy_n(prep.tx.data(), copy_tx, res.rx.data());
    }
    if (fault.kind == BusFault::Kind::DropReply) {
        std::fill(res.rx.begin(), res.rx.end(), idle_fill);
    } else if (fault.kind == BusFault::Kind::CorruptReplyByte) {
        corruptByte(res.rx, fault.byte_index, fault.xor_mask);
    }

    // Build slave's received request bytes.
    // Both drivers size their receive buffer from rx_capacity.
    const size_t max_rx = prep.rx_capacity;
    const size_t delivered_len = master_tx.size() < max_rx ? master_tx.size() : max_rx;
    std::vector<uint8_t> slave_rx(master_tx.begin(), master_tx.begin() + static_cast<std::ptrdiff_t>(delivered_len));
    if (fault.kind == BusFault::Kind::DropRequest) {
        std::fill(slave_rx.begin(), slave_rx.end(), 0x00U);
    } else if (fault.kind == BusFault::Kind::CorruptRequestByte) {
        corruptByte(slave_rx, fault.byte_index, fault.xor_mask);
    } else if (fault.kind == BusFault::Kind::TruncateRequest && fault.byte_index < slave_rx.size()) {
        slave_rx.resize(fault.byte_index);
    }

    const bool have_start = (fault.kind != BusFault::Kind::NoExchangeStart);
    const TimeUs start = m_clock;
    const TimeUs done = start + m_proc_delay_us;
    slave->onTransfer(slave_rx, start, have_start, done);

    res.status = BusStatus::Ok;
    return res;
}

} // namespace aux_test
