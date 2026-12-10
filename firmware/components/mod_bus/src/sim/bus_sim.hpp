#pragma once

// bus.sim (native builds only: the native tests and vdev): a bus that hosts a
// simulated aux for each node that attaches - the aux firmware's common code
// (aux_common's LinkSlave) on a built-in ESP32-S3-like board and a simulated
// HAL. See README.md.

#include <cstdint>

#include "core/module_type.hpp"

namespace mod_bus::sim {

extern const core::ModuleType kBusSimType;

/// The simulated board: GPIO 1..18 can each be a motor PWM (MCPWM), a DIR, an
/// encoder pin (PCNT) or a servo (LEDC); GPIO 18 is unsafe at reset.
inline constexpr uint8_t kFirstPin = 1;
inline constexpr uint8_t kLastPin = 18;
inline constexpr uint8_t kUnsafePin = 18;

/// What the simulated aux at `node_id` on the first running bus.sim instance
/// (in start order; the next one once it is destroyed) drives and reads, for
/// tests and vdev's plant. False if there is no such aux (absent, or no
/// bus.sim running). Both calls are safe from any thread except a loop's
/// tick: they take a lock that bus.sim's start, attach and destructor take.
struct SimChannelState {
    bool open = false;
    /// The channel's class as its last open gave it (the aux link's
    /// ChannelClass wire value: 1 motor, 2 encoder, 3 servo, 4 closed loop), 0 for none
    /// since the aux booted. A closed channel keeps it.
    uint8_t cls = 0;
    uint16_t motor_magnitude = 0; ///< 0..32767
    bool motor_reverse = false;
    bool driver_enabled = false; ///< shared driver enable of this simulated aux
    uint16_t servo_pulse_us = 0;
    int32_t encoder_count = 0;
};
bool simChannel(uint8_t node_id, uint8_t channel, SimChannelState &state);
/// Set the count the simulated encoder channel reads.
bool setSimEncoder(uint8_t node_id, uint8_t channel, int32_t count);

} // namespace mod_bus::sim
