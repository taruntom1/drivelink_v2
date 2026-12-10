#include "drivelink/protocol/aux_link/transfer.hpp"

#include <cstring>

namespace drivelink::protocol::aux_link {

namespace {

size_t packTransfer(size_t cyclic_wire_bytes, size_t expected_cyclic_bytes, std::span<const uint8_t> cyclic_frame,
                    std::span<const uint8_t> mailbox_frame, uint8_t *out, size_t capacity)
{
    if (out == nullptr || cyclic_frame.size() != expected_cyclic_bytes || cyclic_frame.size() > cyclic_wire_bytes) {
        return 0;
    }
    const bool packed = !mailbox_frame.empty();
    if (packed && mailbox_frame.size() != kMailboxFrameBytes) {
        return 0;
    }
    const size_t total = cyclic_wire_bytes + (packed ? kMailboxFrameBytes : 0U);
    if (capacity < total) {
        return 0;
    }
    std::memcpy(out, cyclic_frame.data(), cyclic_frame.size());
    if (cyclic_wire_bytes > cyclic_frame.size()) {
        std::memset(out + cyclic_frame.size(), 0, cyclic_wire_bytes - cyclic_frame.size());
    }
    if (packed) {
        std::memcpy(out + cyclic_wire_bytes, mailbox_frame.data(), mailbox_frame.size());
    }
    return total;
}

} // namespace

TransferGeometry transferGeometry(Transport transport, const Layout &layout)
{
    const size_t cmd = layout.commandFrameBytes();
    const size_t state = layout.stateFrameBytes();
    if (cmd > kMaxCommandFrameBytes || state > kMaxStateFrameBytes) {
        return {};
    }
    TransferGeometry g;
    switch (transport) {
    case Transport::Spi: {
        const size_t l = roundUp4(cmd > state ? cmd : state);
        g.rx_cyclic_bytes = l;
        g.tx_cyclic_bytes = l;
        g.rx_mailbox_offset = l;
        g.tx_mailbox_offset = l;
        break;
    }
    case Transport::I2c:
        g.rx_cyclic_bytes = cmd;
        g.tx_cyclic_bytes = state;
        g.rx_mailbox_offset = cmd;
        g.tx_mailbox_offset = state;
        break;
    }
    return g;
}

size_t packReply(Transport transport, const Layout &layout, std::span<const uint8_t> cyclic_frame,
                 std::span<const uint8_t> mailbox_frame, uint8_t *out, size_t capacity)
{
    const TransferGeometry g = transferGeometry(transport, layout);
    return packTransfer(g.tx_cyclic_bytes, layout.stateFrameBytes(), cyclic_frame, mailbox_frame, out, capacity);
}

size_t packRequest(Transport transport, const Layout &layout, std::span<const uint8_t> cyclic_frame,
                   std::span<const uint8_t> mailbox_frame, uint8_t *out, size_t capacity)
{
    const TransferGeometry g = transferGeometry(transport, layout);
    return packTransfer(g.rx_cyclic_bytes, layout.commandFrameBytes(), cyclic_frame, mailbox_frame, out, capacity);
}

} // namespace drivelink::protocol::aux_link
