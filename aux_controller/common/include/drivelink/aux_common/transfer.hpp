#pragma once

/// Transfer framing for packed transports: the geometry (SPI padding to `L`,
/// I2C concatenation, packed offsets) is shared with DriveLink in
/// `drivelink/protocol/aux_link/transfer.hpp`; this header brings it into
/// `aux_common` and adds the reply a target's transport driver loads.

#include <cstddef>
#include <cstdint>
#include <span>

#include "drivelink/protocol/aux_link/transfer.hpp"

namespace drivelink::aux_common {

namespace link = drivelink::protocol::aux_link;

using link::kMaxCyclicTransferBytes;
using link::kMaxTransferBytes;
using link::packReply;
using link::packRequest;
using link::roundUp4;
using link::TransferGeometry;
using link::transferGeometry;

/// The reply a target transport driver loads for the next exchange.
struct PreparedReply {
    /// Framed reply bytes (zero-padded to L on SPI; includes the packed
    /// mailbox reply when `packed` is true).
    std::span<const uint8_t> tx;
    /// Minimum RX capacity the transport should accept without truncating the
    /// peer's request (covers unexpected packed transfers and layout switches;
    /// multiple of 4 on SPI). The master may clock more than `tx.size()`
    /// bytes (an unexpected packed transfer, a layout switch): past `tx` the
    /// aux must send bytes that fail every frame check, so an extra mailbox
    /// frame fails its CRC cleanly. LinkSlave keeps the storage behind `tx`
    /// zero up to `rx_capacity`, so an SPI driver may clock `tx.data()` for
    /// `rx_capacity` bytes (or copy `tx` and zero-fill its DMA buffer); an
    /// I2C driver sends filler (zero or 0xFF) for reads past `tx.size()`
    /// rather than stretching SCL.
    size_t rx_capacity = 0;
    /// True when `tx` carries a packed mailbox reply after the cyclic state.
    bool packed = false;
};

} // namespace drivelink::aux_common
