#pragma once
#include "core_os/types.hpp"
#include "drivelink/hwcaps/board.hpp"
#include <memory>
#include <span>

namespace mod_imu_bno055 {
struct BusConfig {
    uint8_t unit = 0, sda = 255, scl = 255, address = 0x28;
    uint32_t hz = 400000;
    uint16_t timeout_ms = 10;
};
// The settings the module supports. A 54-byte sample is about 5.1 ms at
// 100 kHz before stretching/scheduling: the clocks are restricted to sustain
// the factory 100 Hz usage.
constexpr bool validTiming(const BusConfig &c) {
    return c.address >= 0x28 && c.address <= 0x29 && c.hz >= 100000 && c.hz <= 400000 &&
        c.timeout_ms >= 10 && c.timeout_ms <= 20;
}
// validTiming(), and the hardware on `board`: SDA and SCL are two module pins
// of the board, and the unit is an I2C unit of its MCU that serves them (a
// pool unit on a GPIO-matrix MCU, else a unit both pins have the function on).
bool validBusConfig(const BusConfig &c, const drivelink::hwcaps::Board &board);
// Blocking interface; only a non-real-time module's boot, tick and paused
// action may use it. Driver waits use a bounded tick-rounded timeout; see
// the backend (10..20 ms requested becomes 20..30 ms per wait at 100 Hz).
class Bus {
public:
    virtual ~Bus() = default;
    virtual core_os::Err read(uint8_t reg, std::span<uint8_t> out) = 0;
    virtual core_os::Err write(uint8_t reg, std::span<const uint8_t> bytes) = 0;
    virtual void delayMs(uint32_t ms) = 0; // minimum settling time
};
std::unique_ptr<Bus> openBus(const BusConfig &config, core_os::Err &err,
                             uint8_t instance = 0, uint16_t *conflict = nullptr);
} // namespace mod_imu_bno055
