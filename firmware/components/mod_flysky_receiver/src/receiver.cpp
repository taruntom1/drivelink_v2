#include "mod_flysky_receiver/receiver.hpp"

#include "drivelink/protocol/wire_codec.hpp"

#include <algorithm>
#include <cstring>

namespace mod_flysky_receiver {
namespace wire = drivelink::protocol::wire;

bool Decoder::push(uint8_t byte, RawChannels &channels)
{
    if (m_size == 1 && byte != kChannelCommand) {
        reset();
    }
    if (m_size == 0 && byte != kFrameSize) {
        return false;
    }

    m_frame[m_size++] = byte;
    if (m_size < kFrameSize) {
        return false;
    }

    constexpr size_t kChecksumOffset = kFrameSize - 2;
    uint16_t expected = 0xffff;
    for (size_t i = 0; i < kChecksumOffset; ++i) {
        expected -= m_frame[i];
    }
    wire::Reader checksum(m_frame.data() + kChecksumOffset, 2);
    if (checksum.readU16Le() != expected) {
        resynchronize();
        return false;
    }

    wire::Reader slots(m_frame.data() + 2, kChecksumOffset - 2);
    for (auto &channel : channels) {
        channel = slots.readU16Le() & 0x0fff;
    }
    reset();
    return true;
}

void Decoder::resynchronize()
{
    // A truncated candidate can already contain the start of the next frame.
    for (size_t i = 1; i < m_size; ++i) {
        if (m_frame[i] == kFrameSize && (i + 1 == m_size || m_frame[i + 1] == kChannelCommand)) {
            m_size -= i;
            std::memmove(m_frame.data(), m_frame.data() + i, m_size);
            return;
        }
    }
    reset();
}

bool Receiver::ingest(std::span<const uint8_t> bytes, uint64_t now_us)
{
    Sample next;
    bool updated = false;
    for (const uint8_t byte : bytes) {
        if (m_decoder.push(byte, next.raw)) {
            updated = true;
        }
    }
    if (!updated) {
        return false;
    }

    for (size_t i = 0; i < kChannelCount; ++i) {
        const auto &cal = m_calibration[i];
        const int64_t offset = int64_t{next.raw[i]} - cal.center;
        const int64_t span = offset < 0
            ? int64_t{cal.center} - cal.minimum
            : int64_t{cal.maximum} - cal.center;
        const float scaled = static_cast<float>(offset) / static_cast<float>(span);
        next.normalized[i] = std::clamp(scaled, -1.0f, 1.0f);
    }
    next.received_us = now_us;
    m_sample = next;
    return true;
}

bool Receiver::setCalibration(size_t channel_index, Calibration calibration)
{
    if (channel_index >= kChannelCount || calibration.minimum >= calibration.center
        || calibration.center >= calibration.maximum) {
        return false;
    }
    m_calibration[channel_index] = calibration;
    return true;
}

std::optional<uint64_t> Receiver::ageUs(uint64_t now_us) const
{
    if (!m_sample) {
        return std::nullopt;
    }
    return now_us - std::min(now_us, m_sample->received_us);
}

Freshness Receiver::freshness(uint64_t now_us) const
{
    const auto age = ageUs(now_us);
    if (!age) {
        return Freshness::Waiting;
    }
    return *age < m_timeout_us ? Freshness::Fresh : Freshness::Stale;
}

} // namespace mod_flysky_receiver
