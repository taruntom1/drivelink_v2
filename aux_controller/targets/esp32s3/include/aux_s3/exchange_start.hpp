#pragma once

/// When an exchange started on the wire, from what the S3 slave drivers
/// timestamp (design §5.6). Pure: the drivers take the timestamps (esp_timer
/// µs) and these functions turn them into the exchange start.
///
/// - SPI: the NSS falling edge. A GPIO interrupt logs every edge in a ring;
///   the exchange is the one whose transfer ended at `end`, so its start is
///   the latest logged edge at or before `end`. Matching by time, not by
///   count: an exchange the master clocked while no reply was queued leaves
///   an edge but no transfer.
/// - I2C: the first request byte arriving (the RX FIFO watermark at one
///   byte) minus two byte times (the address and the byte itself). It is
///   used only when it lies where it should: from the first byte to the
///   read-address match the master clocks the other request bytes and the
///   read address, `request_bytes` byte times, ±25 %. Otherwise (a bus fault
///   left a stale first byte) the start is the match minus the whole
///   request's bit time: `request_bytes + 2` byte times.

#include <cstddef>
#include <cstdint>
#include <span>

namespace aux_s3 {

/// The latest edge time at or before `end` among the ring's last `count`
/// pushes (`ring[i % size]` holds push i); false if none is there.
inline bool latestEdgeAtOrBefore(std::span<const int64_t> ring, uint32_t count, int64_t end, int64_t &out)
{
    const uint32_t size = static_cast<uint32_t>(ring.size());
    if (size == 0) {
        return false;
    }
    const uint32_t oldest = count > size ? count - size : 0U;
    for (uint32_t i = count; i > oldest; --i) {
        const int64_t t = ring[(i - 1U) % size];
        if (t <= end) {
            out = t;
            return true;
        }
    }
    return false;
}

/// Bit times of 9-bit I2C bytes (8 data bits and the ACK) at `clock_hz`, in µs.
constexpr int64_t i2cByteTimesUs(size_t bytes, uint32_t clock_hz)
{
    return clock_hz == 0 ? 0 : static_cast<int64_t>(bytes) * 9 * 1000000 / static_cast<int64_t>(clock_hz);
}

struct I2cStartInput {
    int64_t first_byte_us = 0; ///< the first request byte's RX interrupt
    bool have_first_byte = false;
    int64_t match_us = 0;      ///< the read-address match (the request is complete)
    size_t request_bytes = 0;  ///< request bytes written (no address)
    uint32_t clock_hz = 0;     ///< the master's SCL clock
};

struct I2cStart {
    int64_t start_us = 0;
    bool from_first_byte = false; ///< false: the fallback from the match
};

constexpr I2cStart i2cExchangeStart(const I2cStartInput &in)
{
    const int64_t fallback = in.match_us - i2cByteTimesUs(in.request_bytes + 2U, in.clock_hz);
    if (in.have_first_byte && in.request_bytes > 0 && in.clock_hz > 0) {
        const int64_t expected = i2cByteTimesUs(in.request_bytes, in.clock_hz);
        const int64_t measured = in.match_us - in.first_byte_us;
        if (measured * 4 >= expected * 3 && measured * 4 <= expected * 5) {
            return {in.first_byte_us - i2cByteTimesUs(2, in.clock_hz), true};
        }
    }
    return {fallback, false};
}

} // namespace aux_s3
