#pragma once

#include <span>

#include "bus_master/i2c_clear.hpp"
#include "core_os/types.hpp"

namespace bus_master {

enum class I2cFailure { Aborted, Timeout, Driver };
I2cFailure i2cFailure(core_os::Err err);

class I2cMaster {
public:
    class Device {
    public:
        Device() = default;
        Device(const Device &) = delete;
        Device &operator=(const Device &) = delete;
        bool ready() const { return m_handle != nullptr; }

    private:
        friend class I2cMaster;
        void *m_handle = nullptr;
    };

    I2cMaster() = default;
    ~I2cMaster();
    I2cMaster(const I2cMaster &) = delete;
    I2cMaster &operator=(const I2cMaster &) = delete;

    core_os::Err open(uint8_t unit, uint8_t sda, uint8_t scl);
    core_os::Err close();
    core_os::Err add(Device &device, uint8_t address, uint32_t hz);
    core_os::Err remove(Device &device);

    // Blocking, bounded per driver wait. A nonempty RX span requests a
    // repeated START and read. Callers serialize I/O and device changes.
    core_os::Err transfer(const Device &device, std::span<const uint8_t> tx,
                          std::span<uint8_t> rx, uint16_t timeout_ms, int64_t *called_at_us = nullptr);
    uint8_t lowLines() const;
    I2cClearResult clearLines(); // only with the controller closed

private:
    void *m_handle = nullptr;
    uint8_t m_sda = 0;
    uint8_t m_scl = 0;
    bool m_gpio_clear_mode = false;
};

} // namespace bus_master
