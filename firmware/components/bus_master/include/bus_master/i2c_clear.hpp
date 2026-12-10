#pragma once

#include <cstdint>

namespace bus_master {

inline constexpr uint8_t kSdaLow = 1;
inline constexpr uint8_t kSclLow = 2;

struct I2cClearResult {
    int32_t error = 0;
    uint8_t low = 0;
};

/// Pins supplies an open-drain setter, readers, and a bounded µs delay.
/// Leave the lines released, including after a stretching/held-low timeout.
template <typename Pins>
bool clockI2cClear(Pins &pins)
{
    constexpr uint32_t kHalfPeriodUs = 5;
    constexpr uint32_t kStretchLimitUs = 100;
    const auto waitForScl = [&] {
        for (uint32_t elapsed = 0; elapsed < kStretchLimitUs; elapsed += kHalfPeriodUs) {
            if (pins.sclHigh()) {
                return true;
            }
            pins.delayUs(kHalfPeriodUs);
        }
        return pins.sclHigh();
    };

    pins.setSda(true);
    pins.setScl(true);
    if (!waitForScl()) {
        return false;
    }
    for (unsigned pulse = 0; pulse < 9U && !pins.sdaHigh(); ++pulse) {
        pins.setScl(false);
        pins.delayUs(kHalfPeriodUs);
        pins.setScl(true);
        if (!waitForScl()) {
            return false;
        }
        pins.delayUs(kHalfPeriodUs);
    }
    if (!pins.sdaHigh()) {
        return false;
    }

    // Take SDA low while SCL is low, then release SDA while SCL is high.
    pins.setScl(false);
    pins.setSda(false);
    pins.delayUs(kHalfPeriodUs);
    pins.setScl(true);
    const bool clock_released = waitForScl();
    pins.delayUs(kHalfPeriodUs);
    pins.setSda(true);
    pins.delayUs(kHalfPeriodUs);
    return clock_released && pins.sclHigh() && pins.sdaHigh();
}

} // namespace bus_master
