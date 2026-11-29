#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

namespace mod_flysky_receiver {

inline constexpr size_t kChannelCount = 10;
using RawChannels = std::array<uint16_t, kChannelCount>;

class Decoder {
public:
    // Writes all channels only when this byte completes a valid frame.
    bool push(uint8_t byte, RawChannels &channels);
    void reset() { m_size = 0; }

private:
    static constexpr size_t kFrameSize = 32;
    static constexpr uint8_t kChannelCommand = 0x40;

    void resynchronize();

    std::array<uint8_t, kFrameSize> m_frame{};
    size_t m_size = 0;
};

struct Calibration {
    int32_t minimum = 1000;
    int32_t center = 1500;
    int32_t maximum = 2000;
};

struct Sample {
    RawChannels raw{};
    std::array<float, kChannelCount> normalized{};
    uint64_t received_us = 0;
};

enum class Freshness { Waiting, Fresh, Stale };

class Receiver {
public:
    // Keeps the last valid frame completed in the chunk and reports whether it updated.
    bool ingest(std::span<const uint8_t> bytes, uint64_t now_us);
    void resetDecoder() { m_decoder.reset(); }

    bool setCalibration(size_t channel_index, Calibration calibration);
    void setTimeoutUs(uint64_t timeout_us) { m_timeout_us = timeout_us; }

    const std::optional<Sample> &sample() const { return m_sample; }
    std::optional<uint64_t> ageUs(uint64_t now_us) const;
    Freshness freshness(uint64_t now_us) const;

private:
    Decoder m_decoder;
    std::array<Calibration, kChannelCount> m_calibration{};
    std::optional<Sample> m_sample;
    uint64_t m_timeout_us = 100'000;
};

} // namespace mod_flysky_receiver
