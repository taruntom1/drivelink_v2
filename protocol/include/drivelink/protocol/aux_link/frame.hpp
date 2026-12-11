#pragma once

/// The aux link frame (docs/protocol/aux-link.md):
///
///     VERSION u8 | KIND u8 | NODE_ID u8 | SEQ u8 | payload | CRC16
///
/// - The same bytes on every bus; a transport adds only its own wrapping
///   (SPI padding and the like).
/// - CRC16 is crc16Ccitt() over every byte before it, little-endian.
/// - There is no length field: the length of every frame is fixed per session
///   for its exchange kind and direction, so a receiver decodes a frame at the
///   length its own layout gives and ignores any bytes after it.
/// - A request carries DriveLink's sequence for its kind; a reply carries the
///   sequence of the last good request of its kind.

#include <cstddef>
#include <cstdint>

namespace drivelink::protocol::aux_link {

/// The aux link version. Independent of the core, time and diag versions;
/// peers with different versions refuse each other.
inline constexpr uint8_t kVersion = 3;

inline constexpr size_t kHeaderBytes = 4;
inline constexpr size_t kCrcBytes = 2;
inline constexpr size_t kFrameOverhead = kHeaderBytes + kCrcBytes;

/// Exchange kind and direction. Bit 7 marks a reply.
enum class Kind : uint8_t {
    CyclicRequest = 0x01,
    MailboxRequest = 0x02,
    CyclicReply = 0x81,
    MailboxReply = 0x82,
};

constexpr bool isReply(Kind kind) { return (static_cast<uint8_t>(kind) & 0x80U) != 0U; }

constexpr bool isKind(uint8_t value)
{
    return value == 0x01U || value == 0x02U || value == 0x81U || value == 0x82U;
}

/// Size of a frame with `payload_bytes` of payload.
constexpr size_t frameBytes(size_t payload_bytes) { return payload_bytes + kFrameOverhead; }

struct FrameHeader {
    Kind kind = Kind::CyclicRequest;
    uint8_t node_id = 0;
    uint8_t seq = 0;
};

/// Why a frame was rejected, in the order the checks run.
enum class FrameError : uint8_t {
    None = 0,
    Short,     ///< fewer bytes than the expected frame
    Version,   ///< another aux link version
    Kind,      ///< not a kind, or not the kind the caller expects
    Crc,       ///< CRC16 mismatch
    NodeId,    ///< another node's frame
    Malformed, ///< the payload breaks its layout (reserved bits, out-of-range values)
};

/// Write the header and the CRC around a payload already placed at
/// `frame + kHeaderBytes`, so codecs build payloads in place.
/// @return The frame size, or 0 (nothing written) if `frame` is null or the
///         frame does not fit in `capacity`.
size_t sealFrame(uint8_t *frame, size_t capacity, const FrameHeader &header, size_t payload_bytes);

/// Encode a frame from a separate payload buffer.
/// @return The frame size, or 0 (nothing written) on a null buffer, a null
///         payload with a nonzero length, or a frame that does not fit.
size_t encodeFrame(uint8_t *out, size_t capacity, const FrameHeader &header, const uint8_t *payload,
                   size_t payload_bytes);

/// Check the frame of `payload_bytes` payload at the start of `data`, which
/// may hold more bytes (transport padding). Checks length, version, kind
/// (`expected`), CRC, then the node id (`node_id`). On success sets `header`
/// and returns None; the payload is at `data + kHeaderBytes`. On failure
/// `header` is unchanged.
FrameError checkFrame(const uint8_t *data, size_t len, size_t payload_bytes, Kind expected, uint8_t node_id,
                      FrameHeader &header);

} // namespace drivelink::protocol::aux_link
