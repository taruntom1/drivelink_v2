#include "drivelink/aux_common/watchdog.hpp"

#include "drivelink/protocol/aux_link/cyclic.hpp"

namespace drivelink::aux_common {

void Watchdog::configure(uint16_t timeout_ms, TimeUs now)
{
    m_enabled = true;
    m_expired = false;
    m_timeout_us = static_cast<uint32_t>(timeout_ms) * 1000U;
    m_last_feed = now;
}

void Watchdog::disable()
{
    m_enabled = false;
    m_expired = false;
    m_latched = false;
    m_trip_gen_pending = false;
    m_have_gen = false; // the old DriveLink's generation means nothing now
}

void Watchdog::feed(TimeUs now, uint16_t arm_gen)
{
    m_last_feed = now;
    m_expired = false;
    if (m_latched) {
        if (m_trip_gen_pending) {
            // Tripped before any generation was known: the first one seen is
            // the trip's, and only a newer one releases.
            m_trip_gen = arm_gen;
            m_trip_gen_pending = false;
        } else if (protocol::aux_link::armGenNewer(arm_gen, m_trip_gen)) {
            m_latched = false;
        }
    }
    m_last_gen = arm_gen;
    m_have_gen = true;
}

bool Watchdog::poll(TimeUs now)
{
    if (!m_enabled || m_expired || !hasElapsed(now, m_last_feed, m_timeout_us)) {
        return false;
    }
    m_expired = true;
    if (!m_latched) {
        m_latched = true;
        m_trip_gen = m_last_gen;
        m_trip_gen_pending = !m_have_gen;
    }
    ++m_trips;
    return true;
}

} // namespace drivelink::aux_common
