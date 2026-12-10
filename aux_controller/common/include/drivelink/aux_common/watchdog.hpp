#pragma once

/// The aux watchdog (design §6.1, docs/protocol/aux-link.md "Watchdog"):
/// no valid command for the configured timeout trips it. The trip is
/// **latched**: it stays (STATUS bit 0, every motor forced) until a command
/// carries an arm generation strictly newer than the one active at the trip,
/// or until the aux drops its configuration (disable()). Frames that resume
/// with the same generation end the timeout but release nothing.

#include <cstdint>

#include "drivelink/aux_common/time.hpp"

namespace drivelink::aux_common {

class Watchdog {
public:
    /// Start timing with `timeout_ms` from `now` (START). A latched trip stays.
    void configure(uint16_t timeout_ms, TimeUs now);

    /// Stop timing, clear the latch and forget the arm generation: the aux
    /// dropped its configuration (DriveLink rebooted, so its arm generation
    /// restarted), and every output is off until a new CONFIGURE and START.
    void disable();

    /// A valid command arrived carrying `arm_gen`: restart the timeout and
    /// release the latch if `arm_gen` is newer than the one at the trip. Call
    /// it for every valid command, configured image or empty, also while
    /// disabled, so the generation is known at a trip.
    void feed(TimeUs now, uint16_t arm_gen);

    /// Check the timeout. True once per trip, on the poll that trips.
    bool poll(TimeUs now);

    bool enabled() const { return m_enabled; }
    /// No valid command for the timeout, and none since.
    bool expired() const { return m_expired; }
    /// STATUS bit 0: motors stay forced while it is set.
    bool latched() const { return m_latched; }
    uint32_t trips() const { return m_trips; }

private:
    bool m_enabled = false;
    bool m_expired = false;
    bool m_latched = false;
    bool m_have_gen = false;
    bool m_trip_gen_pending = false; ///< tripped before any generation was seen
    uint16_t m_last_gen = 0;
    uint16_t m_trip_gen = 0;
    uint32_t m_timeout_us = 0;
    TimeUs m_last_feed = 0;
    uint32_t m_trips = 0;
};

} // namespace drivelink::aux_common
