#pragma once

/// Bus transfer geometry of the aux link on packed transports
/// (docs/protocol/aux-link.md "Exchanges"): one bus transfer carries the
/// cyclic frame and, when announced one tick ahead, the mailbox frame after it.
///
/// - **SPI:** the cyclic frame is zero-padded to
///   `L = roundUp4(max(command frame, state frame))`; a mailbox frame follows
///   at offset `L` (`L + 32` bytes in all). Both directions use `L`.
/// - **I2C:** the cyclic frame has no padding; a mailbox frame follows it at
///   once (`command + 32` bytes written, `state + 32` read).
///
/// "Request" is DriveLink to the aux, "reply" the aux to DriveLink. Both ends
/// (DriveLink's link.aux node and the aux's LinkSlave) use these functions,
/// so the byte geometry is defined once. No allocation; bounded work.

#include <cstddef>
#include <cstdint>
#include <span>

#include "drivelink/protocol/aux_link/channels.hpp"
#include "drivelink/protocol/aux_link/mailbox.hpp"
#include "drivelink/protocol/aux_link/session.hpp"

namespace drivelink::protocol::aux_link {

/// Round `n` up to a multiple of 4 bytes (SPI DMA and offset alignment).
constexpr size_t roundUp4(size_t n) { return (n + 3U) & ~size_t{3U}; }

/// Largest cyclic-only transfer for any 16-channel layout (SPI L for 16
/// encoders: roundUp4(141) = 144).
inline constexpr size_t kMaxCyclicTransferBytes =
    roundUp4(kMaxCommandFrameBytes > kMaxStateFrameBytes ? kMaxCommandFrameBytes : kMaxStateFrameBytes);

/// Largest packed transfer (cyclic + mailbox) for any 16-channel layout (176).
inline constexpr size_t kMaxTransferBytes = kMaxCyclicTransferBytes + kMailboxFrameBytes;

/// Wire sizes and packed-mailbox offsets for one transport and cyclic layout.
struct TransferGeometry {
    size_t rx_cyclic_bytes = 0;   ///< cyclic-only request bytes on the wire (SPI: L, I2C: command frame)
    size_t tx_cyclic_bytes = 0;   ///< cyclic-only reply bytes on the wire (SPI: L, I2C: state frame)
    size_t rx_mailbox_offset = 0; ///< offset of a packed mailbox request in the request
    size_t tx_mailbox_offset = 0; ///< offset of a packed mailbox reply in the reply

    /// Request bytes, with or without a packed mailbox frame.
    constexpr size_t rxBytes(bool packed) const { return rx_cyclic_bytes + (packed ? kMailboxFrameBytes : 0U); }

    /// Reply bytes, with or without a packed mailbox frame.
    constexpr size_t txBytes(bool packed) const { return tx_cyclic_bytes + (packed ? kMailboxFrameBytes : 0U); }
};

/// The transfer geometry for `transport` and `layout`. A transport outside
/// Transport gives an all-zero geometry.
TransferGeometry transferGeometry(Transport transport, const Layout &layout);

/// Pack a reply (the aux): the cyclic state frame, plus an optional 32-byte
/// mailbox reply, into `out` for `transport` and `layout`.
/// @return The transfer length, or 0 on bad inputs or a small buffer.
size_t packReply(Transport transport, const Layout &layout, std::span<const uint8_t> cyclic_frame,
                 std::span<const uint8_t> mailbox_frame, uint8_t *out, size_t capacity);

/// Pack a request (DriveLink): the cyclic command frame, plus an optional
/// 32-byte mailbox request, into `out` for `transport` and `layout`.
/// @return The transfer length, or 0 on bad inputs or a small buffer.
size_t packRequest(Transport transport, const Layout &layout, std::span<const uint8_t> cyclic_frame,
                   std::span<const uint8_t> mailbox_frame, uint8_t *out, size_t capacity);

} // namespace drivelink::protocol::aux_link
