#include "cascade.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>

namespace cascade {

float Cascade::step(const Step &s)
{
    if (m_reset_pending) {
        m_hold[0] = 0; m_hold[1] = 0; m_hold[2] = s.position;
        vel.reset(); pos.reset(); duty = 0; velocity_target = 0;
        m_reset_pending = false;
    }
    if (!m_armed) { duty = 0; return duty; }
    if (!std::isfinite(s.position) || !std::isfinite(s.velocity)) {
        // A feedback fault is reported by the feedback itself. Never send a
        // nonfinite measurement into control.
        duty = 0; vel.reset(); pos.reset(); return duty;
    }
    if (m_switch_pending) {
        m_hold[0] = std::clamp(duty, -s.duty_limit, s.duty_limit);
        m_hold[1] = std::clamp(s.velocity, -s.velocity_limit, s.velocity_limit);
        m_hold[2] = s.position;
        vel.track(s.velocity, s.velocity, m_hold[0], s.duty_limit);
        pos.track(s.position, s.position, m_hold[1], s.velocity_limit);
        velocity_target = m_hold[1];
        waiting = true; m_switch_pending = false;
        duty = m_hold[0];
        return duty; // even a post-boundary command waits for the next step
    }
    const auto index = static_cast<size_t>(s.mode);
    if (s.fresh) { m_hold[index] = s.input; waiting = false; }
    if (s.mode == Mode::OpenLoop) {
        duty = std::clamp(m_hold[0], -s.duty_limit, s.duty_limit);
        velocity_target = 0;
    } else {
        velocity_target = s.mode == Mode::Position ?
            pos.compute(s.position, m_hold[2], s.dt_s, s.velocity_limit) :
            std::clamp(m_hold[1], -s.velocity_limit, s.velocity_limit);
        duty = vel.compute(s.velocity, velocity_target, s.dt_s, s.duty_limit);
    }
    return duty;
}

void Cascade::armTransition(bool armed)
{
    m_armed = armed; m_reset_pending = true; m_switch_pending = false;
    duty = 0; waiting = true;
    vel.reset(); pos.reset();
}

void Cascade::modeChanged()
{
    m_switch_pending = m_armed; waiting = true;
}

} // namespace cascade
