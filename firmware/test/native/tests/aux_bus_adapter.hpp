#pragma once

// A mod_bus::Bus over aux_test::FakeBus (aux_controller/test/support), for
// the AuxLinkEngine tests and the DriveLink half of the conformance suite:
// start() runs the transfer at once and poll() hands back its result, as a
// bus whose exchange finishes before the next tick. The engine's clock is the
// FakeBus clock. Tests only: it allocates.

#include <array>
#include <cstdint>
#include <functional>
#include <span>
#include <vector>

#include "aux_test/fake_bus.hpp"
#include "drivelink/protocol/aux_link/cyclic.hpp"
#include "mod_bus/bus.hpp"

namespace aux_link_test {

class FakeBusAdapter final : public mod_bus::Bus {
public:
    explicit FakeBusAdapter(aux_test::FakeBus &bus) : m_bus(bus) {}

    const drivelink::hwcaps::Board *board = nullptr;
    const drivelink::hwcaps::Board *simulatedBoard() const override { return board; }

    mod_bus::Framing framing() const override { return static_cast<mod_bus::Framing>(m_bus.transport()); }

    bool attach(uint8_t node_id) override
    {
        if (m_nodes[node_id].attached) {
            return false;
        }
        m_nodes[node_id] = Node{};
        m_nodes[node_id].attached = true;
        return true;
    }

    void detach(uint8_t node_id) override { m_nodes[node_id].attached = false; }

    bool start(uint8_t node_id, std::span<const uint8_t> tx, size_t rx_len) override
    {
        Node &node = m_nodes[node_id];
        if (node.pending_polls > 0) {
            ++starts_while_pending; // the bus API refuses: one exchange at a time
            return false;
        }
        if (!node.attached || tx.empty() || tx.size() > mod_bus::kMaxExchangeBytes ||
            rx_len > mod_bus::kMaxExchangeBytes || refuse_next) {
            refuse_next = false;
            return false;
        }
        node.tx.assign(tx.begin(), tx.end());
        txs.push_back(node.tx);
        const uint8_t target = route_to >= 0 ? static_cast<uint8_t>(route_to) : node_id;
        aux_test::TransferResult result = m_bus.transfer(target, tx, rx_len);
        node.rx = std::move(result.rx);
        node.start_us = static_cast<int64_t>(result.exchange_start);
        starts.push_back(node.start_us);
        node.status = result.status == aux_test::BusStatus::Ok ? mod_bus::ExchangeStatus::Done
                                                               : mod_bus::ExchangeStatus::Failed;
        if (node.status == mod_bus::ExchangeStatus::Done && rewrite_reply) {
            rewrite_reply(node.rx);
        }
        node.pending_polls = late_polls;
        late_polls = 0;
        return true;
    }

    mod_bus::Exchange poll(uint8_t node_id) override
    {
        Node &node = m_nodes[node_id];
        mod_bus::Exchange e;
        if (node.pending_polls > 0) {
            --node.pending_polls;
            e.status = mod_bus::ExchangeStatus::Pending;
            return e;
        }
        e.status = node.status;
        e.start_us = node.start_us;
        e.have_start = node.status != mod_bus::ExchangeStatus::Idle;
        if (node.status == mod_bus::ExchangeStatus::Done) {
            e.rx = node.rx;
        }
        return e;
    }

    uint32_t exchangeTimeUs(size_t tx_bytes, size_t rx_bytes) const override
    {
        return exchange_us + static_cast<uint32_t>(tx_bytes + rx_bytes);
    }

    void setBudget(uint8_t, size_t tx_bytes, size_t rx_bytes) override
    {
        packed_tx_bytes = tx_bytes;
        packed_rx_bytes = rx_bytes;
    }

    void checkedReply(uint8_t, bool valid) override
    {
        if (valid) {
            ++valid_replies;
        } else {
            ++invalid_replies;
        }
    }

    /// The last request decoded as a cyclic command in `layout` (or the
    /// empty image), for checks on flags, force bits and the arm generation.
    bool lastCommand(drivelink::protocol::aux_link::CyclicCommand &command,
                     const drivelink::protocol::aux_link::Layout &layout, uint8_t node_id = 0) const
    {
        if (txs.empty()) {
            return false;
        }
        return decode(txs.back(), command, layout, node_id);
    }

    static bool decode(const std::vector<uint8_t> &tx, drivelink::protocol::aux_link::CyclicCommand &command,
                       const drivelink::protocol::aux_link::Layout &layout, uint8_t node_id = 0)
    {
        namespace link = drivelink::protocol::aux_link;
        link::FrameHeader header;
        link::Image image = link::Image::Configured;
        return link::decodeRequest(layout, node_id, tx.data(), tx.size(), header, command, image) ==
               link::FrameError::None;
    }

    /// Test knobs.
    uint32_t exchange_us = 100;
    size_t packed_tx_bytes = 0;
    size_t packed_rx_bytes = 0;
    unsigned valid_replies = 0;
    unsigned invalid_replies = 0;
    bool refuse_next = false; ///< the next start() fails
    int late_polls = 0;       ///< the next exchange stays pending for this many polls
    int starts_while_pending = 0; ///< start() calls refused because one was pending
    /// Rewrites each reply as it arrives (a reply a correct aux never sends).
    std::function<void(std::vector<uint8_t> &rx)> rewrite_reply;
    int route_to = -1;        ///< send every exchange to this node id instead (a miswired id)
    std::vector<std::vector<uint8_t>> txs;
    std::vector<int64_t> starts;

private:
    struct Node {
        bool attached = false;
        int pending_polls = 0;
        mod_bus::ExchangeStatus status = mod_bus::ExchangeStatus::Idle;
        std::vector<uint8_t> tx;
        std::vector<uint8_t> rx;
        int64_t start_us = 0;
    };

    aux_test::FakeBus &m_bus;
    std::array<Node, 256> m_nodes{};
};

} // namespace aux_link_test
