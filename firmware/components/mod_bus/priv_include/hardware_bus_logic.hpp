#pragma once

#include <algorithm>
#include <array>
#include <bitset>
#include <cstddef>
#include <cstdint>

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

/// Watch one round of decoded replies after a successful I2C bus clear.
/// An absent node supplies no evidence. One valid frame ends the round.
class RecoveryReplies {
public:
    using Addresses = std::bitset<kI2cAddresses>;

    void begin(const Addresses &attached)
    {
        ++m_round;
        m_remaining = attached;
        m_ready = false;
    }

    uint32_t round() const { return m_round; }

    void observed(uint32_t round, uint8_t address, bool valid)
    {
        if (round != m_round) {
            return; // an exchange completed before the bus clear
        }
        if (valid) {
            m_remaining.reset();
            m_ready = false;
        } else if (address < m_remaining.size() && m_remaining.test(address)) {
            m_remaining.reset(address);
            m_ready = m_remaining.none();
        }
    }

    bool takeRebuild()
    {
        const bool ready = m_ready;
        m_ready = false;
        return ready;
    }

private:
    Addresses m_remaining;
    uint32_t m_round = 0;
    bool m_ready = false;
};

} // namespace mod_bus
