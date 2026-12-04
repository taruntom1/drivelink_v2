#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>

#include "mod_bus/bus.hpp"

namespace mod_bus {

constexpr uint32_t bitTimeUs(uint32_t hz, size_t bits)
{
    return static_cast<uint32_t>((bits * uint64_t{1'000'000} + hz - 1U) / hz);
}

constexpr uint32_t spiTimeUs(uint32_t hz, size_t tx, size_t rx)
{
    return bitTimeUs(hz, 8U * drivelink::protocol::aux_link::roundUp4(std::max(tx, rx))) + 26U;
}

constexpr uint32_t i2cTimeUs(uint32_t hz, size_t tx, size_t rx)
{
    // Two address bytes and a bit time each for START, repeated START and STOP.
    return bitTimeUs(hz, 9U * (tx + rx + 2U) + 3U) + 130U;
}

constexpr size_t kI2cAddresses = 128U;
constexpr uint8_t kF411RomAddress = 0x39;

constexpr bool validI2cNode(uint8_t address)
{
    return address >= 0x08 && address <= 0x77 && address != kF411RomAddress;
}

class BusBudget {
public:
    void set(uint8_t node, uint32_t exchange_us)
    {
        if (node >= m_estimates.size()) {
            return;
        }
        m_total_us -= m_estimates[node];
        m_estimates[node] = exchange_us;
        m_total_us += exchange_us;
    }

    bool overloaded(uint32_t period_us, uint32_t before_end_us) const
    {
        constexpr uint32_t kBudgetDivisor = 2;
        const uint32_t remaining_us = period_us - std::min(period_us, before_end_us);
        return m_total_us > remaining_us / kBudgetDivisor;
    }

private:
    std::array<uint32_t, kI2cAddresses> m_estimates{};
    uint64_t m_total_us = 0;
};

class OverloadLatch {
public:
    bool update(bool overloaded, uint32_t period_us, uint32_t elapsed)
    {
        constexpr uint32_t kClearUs = 1'000'000;
        if (overloaded || elapsed != 1U) {
            m_in_budget_us = 0;
            m_active |= overloaded;
        } else if (m_active) {
            m_in_budget_us += std::min(period_us, kClearUs);
            m_active = m_in_budget_us < kClearUs;
        }
        return m_active;
    }

private:
    uint32_t m_in_budget_us = 0;
    bool m_active = false;
};

inline std::optional<int64_t> spiEdgeTime(uint32_t before, uint32_t after, uint32_t edge_us,
                                          int64_t queued_at, int64_t now_us)
{
    // A transfer pending for a full timestamp wrap cannot be matched.
    if (after - before != 1U || now_us < queued_at || now_us - queued_at > UINT32_MAX) {
        return std::nullopt;
    }
    const uint32_t age_us = static_cast<uint32_t>(now_us) - edge_us;
    const int64_t start_us = now_us - age_us;
    return start_us >= queued_at ? std::optional{start_us} : std::nullopt;
}

/// A driver can still own the descriptor and DMA buffers after a failed
/// drain or removal. Abandon the slot in that case, until device reset.
template <typename Slot, typename Drain, typename Remove>
bool retireSpiDevice(std::unique_ptr<Slot> &slot, bool pending, Drain drain, Remove remove)
{
    if ((!pending || drain()) && remove()) {
        return true;
    }
    (void)slot.release();
    return false;
}

} // namespace mod_bus
