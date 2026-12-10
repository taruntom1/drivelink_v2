#include "drivelink/protocol/aux_link/frame.hpp"

#include <cstring>

#include "drivelink/protocol/crc.hpp"

namespace drivelink::protocol::aux_link {

size_t sealFrame(uint8_t *frame, size_t capacity, const FrameHeader &header, size_t payload_bytes)
{
    const size_t size = frameBytes(payload_bytes);
    if (frame == nullptr || payload_bytes > capacity || capacity < size) {
        return 0;
    }
    frame[0] = kVersion;
    frame[1] = static_cast<uint8_t>(header.kind);
    frame[2] = header.node_id;
    frame[3] = header.seq;
    const uint16_t crc = crc16Ccitt(frame, kHeaderBytes + payload_bytes);
    frame[kHeaderBytes + payload_bytes] = static_cast<uint8_t>(crc & 0xFFU);
    frame[kHeaderBytes + payload_bytes + 1U] = static_cast<uint8_t>(crc >> 8U);
    return size;
}

size_t encodeFrame(uint8_t *out, size_t capacity, const FrameHeader &header, const uint8_t *payload,
                   size_t payload_bytes)
{
    if (out == nullptr || (payload == nullptr && payload_bytes > 0U) || payload_bytes > capacity ||
        capacity < frameBytes(payload_bytes)) {
        return 0;
    }
    if (payload_bytes > 0U) {
        std::memmove(&out[kHeaderBytes], payload, payload_bytes);
    }
    return sealFrame(out, capacity, header, payload_bytes);
}

FrameError checkFrame(const uint8_t *data, size_t len, size_t payload_bytes, Kind expected, uint8_t node_id,
                      FrameHeader &header)
{
    if (data == nullptr || payload_bytes > len || len < frameBytes(payload_bytes)) {
        return FrameError::Short;
    }
    if (data[0] != kVersion) {
        return FrameError::Version;
    }
    if (data[1] != static_cast<uint8_t>(expected)) {
        return FrameError::Kind;
    }
    const uint16_t crc = crc16Ccitt(data, kHeaderBytes + payload_bytes);
    const uint16_t got = static_cast<uint16_t>(data[kHeaderBytes + payload_bytes] |
                                               (data[kHeaderBytes + payload_bytes + 1U] << 8U));
    if (crc != got) {
        return FrameError::Crc;
    }
    if (data[2] != node_id) {
        return FrameError::NodeId;
    }
    header.kind = expected;
    header.node_id = data[2];
    header.seq = data[3];
    return FrameError::None;
}

} // namespace drivelink::protocol::aux_link
