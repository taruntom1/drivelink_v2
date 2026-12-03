#pragma once

// Fixed-size statistics for the spike: no allocation while a test runs.

#include <cinttypes>
#include <cstdint>
#include <cstdio>

namespace spike {

/// A histogram of integer samples (µs, or any unit) with `width`-unit bins
/// from `lo` to `lo + kBins * width - 1`; samples outside land in the edge
/// bins but still count in min, max and mean. Quantiles are bin floors.
class Hist {
public:
    static constexpr int32_t kBins = 2048;

    explicit Hist(int32_t lo = 0, int32_t width = 1) : m_lo(lo), m_width(width > 0 ? width : 1) {}

    void reset()
    {
        for (auto &b : m_bins) {
            b = 0;
        }
        m_count = 0;
        m_sum = 0;
        m_min = INT32_MAX;
        m_max = INT32_MIN;
    }

    void add(int32_t v)
    {
        int32_t i = (v - m_lo) / m_width;
        if (i < 0) {
            i = 0;
        } else if (i >= kBins) {
            i = kBins - 1;
        }
        ++m_bins[i];
        ++m_count;
        m_sum += v;
        if (v < m_min) {
            m_min = v;
        }
        if (v > m_max) {
            m_max = v;
        }
    }

    uint32_t count() const { return m_count; }

    /// The smallest bin value at or above fraction `q` of the samples.
    int32_t quantile(double q) const
    {
        if (m_count == 0) {
            return 0;
        }
        const uint64_t want = static_cast<uint64_t>(q * static_cast<double>(m_count) + 0.5);
        uint64_t seen = 0;
        for (int32_t i = 0; i < kBins; ++i) {
            seen += m_bins[i];
            if (seen >= want && seen > 0) {
                return m_lo + i * m_width;
            }
        }
        return m_lo + (kBins - 1) * m_width;
    }

    /// `"name":{"n":..,"min":..,"p50":..,"p99":..,"p999":..,"max":..,"mean":..}`
    void print(const char *name) const
    {
        if (m_count == 0) {
            printf("\"%s\":{\"n\":0}", name);
            return;
        }
        printf("\"%s\":{\"n\":%" PRIu32 ",\"min\":%" PRId32 ",\"p50\":%" PRId32 ",\"p99\":%" PRId32
               ",\"p999\":%" PRId32 ",\"max\":%" PRId32 ",\"mean\":%.2f}",
               name, m_count, m_min, quantile(0.5), quantile(0.99), quantile(0.999), m_max,
               static_cast<double>(m_sum) / static_cast<double>(m_count));
    }

private:
    int32_t m_lo;
    int32_t m_width;
    uint32_t m_bins[kBins] = {};
    uint32_t m_count = 0;
    int64_t m_sum = 0;
    int32_t m_min = INT32_MAX;
    int32_t m_max = INT32_MIN;
};

/// Counts of frame check results, by `FrameError` value.
struct FrameCounts {
    uint32_t ok = 0;
    uint32_t short_ = 0;
    uint32_t version = 0;
    uint32_t kind = 0;
    uint32_t crc = 0;
    uint32_t node = 0;
    uint32_t malformed = 0;
    uint32_t seq = 0; ///< good frame, wrong sequence

    void reset() { *this = FrameCounts{}; }

    uint32_t bad() const { return short_ + version + kind + crc + node + malformed; }

    void print(const char *name) const
    {
        printf("\"%s\":{\"ok\":%" PRIu32 ",\"short\":%" PRIu32 ",\"version\":%" PRIu32 ",\"kind\":%" PRIu32
               ",\"crc\":%" PRIu32 ",\"node\":%" PRIu32 ",\"malformed\":%" PRIu32 ",\"seq\":%" PRIu32 "}",
               name, ok, short_, version, kind, crc, node, malformed, seq);
    }
};

} // namespace spike
