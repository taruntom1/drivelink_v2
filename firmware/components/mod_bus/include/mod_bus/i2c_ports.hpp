#pragma once

#include <array>
#include <atomic>
#include <cstdint>

namespace mod_bus {

/// Identity in InitFailed.arg1. Zero represents a free port.
constexpr uint16_t i2cOwner(uint8_t type, uint8_t instance)
{
    return static_cast<uint16_t>((static_cast<uint16_t>(type) << 8U) | instance);
}

constexpr uint32_t i2cConflict(uint8_t port, uint16_t owner)
{
    return (static_cast<uint32_t>(port) << 16U) | owner;
}

class I2cPortPool {
    friend class I2cPortClaim;
    std::array<std::atomic<uint32_t>, 2> m_owners{};
};

inline I2cPortPool &sharedI2cPorts()
{
    static I2cPortPool pool;
    return pool;
}

/// Holds a port across driver resets and releases it on every setup exit.
class I2cPortClaim {
public:
    I2cPortClaim() = default;
    ~I2cPortClaim() { release(); }
    I2cPortClaim(const I2cPortClaim &) = delete;
    I2cPortClaim &operator=(const I2cPortClaim &) = delete;

    bool acquire(I2cPortPool &pool, uint8_t port, uint16_t owner, uint16_t &conflict)
    {
        conflict = 0;
        if (m_slot || port >= pool.m_owners.size() || owner == 0U) {
            return false;
        }
        auto &slot = pool.m_owners[port];
        uint32_t current = 0;
        if (!slot.compare_exchange_strong(current, owner)) {
            conflict = static_cast<uint16_t>(current);
            return false;
        }
        m_slot = &slot;
        return true;
    }

    /// Setup must roll back its partial hardware before returning false.
    template <typename Initialize>
    bool initialize(I2cPortPool &pool, uint8_t port, uint16_t owner, uint16_t &conflict, Initialize setup)
    {
        if (!acquire(pool, port, owner, conflict)) {
            return false;
        }
        if (setup()) {
            return true;
        }
        release();
        return false;
    }

private:
    void release()
    {
        if (m_slot) {
            m_slot->store(0U);
            m_slot = nullptr;
        }
    }

    std::atomic<uint32_t> *m_slot = nullptr;
};

} // namespace mod_bus
