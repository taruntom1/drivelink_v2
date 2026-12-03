#pragma once

/// Transfer framing for packed transports (docs/protocol/aux-link.md
/// "Exchanges", design §5.4 and §5.7):
///
/// - **SPI:** cyclic frame zero-padded to `L = roundUp4(max(cmd, state))`; an
///   announced mailbox frame follows at offset `L` (`L + 32` bytes total).
/// - **I2C:** cyclic frame with no padding; an announced mailbox frame follows
///   immediately (`cmd + 32` down, `state + 32` up).
///
/// Both LinkSlave (aux) and FakeBus / master helpers use these functions so
/// the byte geometry is defined once. No allocation; bounded work.

#include <cstddef>
#include <cstdint>
#include <span>

#include "drivelink/protocol/aux_link/channels.hpp"
#include "drivelink/protocol/aux_link/mailbox.hpp"
#include "drivelink/protocol/aux_link/session.hpp"

namespace drivelink::aux_common {

namespace link = drivelink::protocol::aux_link;

/// Round `n` up to a multiple of 4 bytes (SPI DMA / offset alignment).
constexpr size_t roundUp4(size_t n) { return (n + 3U) & ~size_t{3U}; }

/// Largest cyclic-only wire transfer for any 16-channel layout (SPI L for 16
/// encoders: roundUp4(141) = 144).
inline constexpr size_t kMaxCyclicTransferBytes =
    roundUp4(link::kMaxCommandFrameBytes > link::kMaxStateFrameBytes ? link::kMaxCommandFrameBytes
                                                                     : link::kMaxStateFrameBytes);

/// Largest packed transfer (cyclic + mailbox) for any 16-channel layout (176).
inline constexpr size_t kMaxTransferBytes = kMaxCyclicTransferBytes + link::kMailboxFrameBytes;

/// Wire sizes and packed-mailbox offsets for one transport and cyclic layout.
struct TransferGeometry {
    size_t rx_cyclic_bytes = 0;   ///< cyclic-only request bytes on the wire (SPI: L, I2C: cmd_len)
    size_t tx_cyclic_bytes = 0;   ///< cyclic-only reply bytes on the wire (SPI: L, I2C: state_len)
    size_t rx_mailbox_offset = 0; ///< offset of a packed mailbox request in rx
    size_t tx_mailbox_offset = 0; ///< offset of a packed mailbox reply in tx

    constexpr size_t rxBytes(bool packed) const
    {
        return rx_cyclic_bytes + (packed ? link::kMailboxFrameBytes : 0U);
    }

    constexpr size_t txBytes(bool packed) const
    {
        return tx_cyclic_bytes + (packed ? link::kMailboxFrameBytes : 0U);
    }
};

/// Compute the transfer geometry for `transport` and `layout`. A transport
/// outside link::Transport gives an all-zero geometry.
TransferGeometry transferGeometry(link::Transport transport, const link::Layout &layout);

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

/// Pack an aux reply (cyclic state frame, plus optional 32-byte mailbox reply)
/// into `out` according to `transport` and `layout`.
/// @return Framed transfer length in bytes, or 0 on bad inputs / small buffer.
size_t packReply(link::Transport transport, const link::Layout &layout, std::span<const uint8_t> cyclic_frame,
                 std::span<const uint8_t> mailbox_frame, uint8_t *out, size_t capacity);

/// Pack a master request (cyclic command frame, plus optional 32-byte mailbox
/// request) into `out` according to `transport` and `layout`.
/// @return Framed transfer length in bytes, or 0 on bad inputs / small buffer.
size_t packRequest(link::Transport transport, const link::Layout &layout, std::span<const uint8_t> cyclic_frame,
                   std::span<const uint8_t> mailbox_frame, uint8_t *out, size_t capacity);

} // namespace drivelink::aux_common
