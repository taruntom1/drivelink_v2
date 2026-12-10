#include "drivelink/aux_common/closed_loop.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <limits>

namespace drivelink::aux_common {
namespace {

void setGains(pid::Kernel &pid, const link::ClosedLoopGains &gains)
{
    pid.kp = gains.kp;
    pid.ki = gains.ki;
    pid.kd = gains.kd;
    pid.cutoff = gains.d_cutoff;
}

link::PidTelemetry telemetry(const pid::Kernel &pid)
{
    // The wire accepts any finite setpoint. A saturated PID may still
    // overflow a diagnostic term while its limited output stays finite.
    const auto finite = [](float term) {
        constexpr float max = std::numeric_limits<float>::max();
        return std::isnan(term) ? 0.0F : std::clamp(term, -max, max);
    };
    return {finite(pid.error), finite(pid.p), finite(pid.i), finite(pid.d), finite(pid.i)};
}

} // namespace

void ClosedLoop::start(uint16_t hz, TimeUs now, const link::ClosedLoopParams &params)
{
    m_period_us = (1000000U + hz - 1U) / hz;
    m_deadline = now + m_period_us;
    m_last_step = now;
    setParams(params);
}

void ClosedLoop::setParams(const link::ClosedLoopParams &params)
{
    if (params.encoder_invert != m_params.encoder_invert || params.counts_per_rev != m_params.counts_per_rev ||
        params.gear_ratio != m_params.gear_ratio) {
        m_estimator.reset();
    }
    m_params = params;
    setGains(m_cascade.vel, params.vel);
    setGains(m_cascade.pos, params.pos);
}

void ClosedLoop::accept(const link::ClosedLoopCommand &cmd, uint16_t arm_gen, bool permitted)
{
    const bool new_arm = arm_gen != m_arm_gen;
    const bool new_mode = cmd.mode != m_mode;
    const bool changed = cmd.counter != m_counter;
    m_counter = cmd.counter;
    if (new_arm || !permitted) {
        force();
    }
    m_arm_gen = arm_gen;
    m_permitted = permitted;
    if (new_mode) {
        m_mode = cmd.mode;
        m_cascade.modeChanged();
        m_fresh = false;
    }
    // An earlier setpoint could have been lost in transit. The boundary
    // establishes a counter baseline even when the aux has never seen it.
    if (permitted && changed && !new_arm && !new_mode) {
        m_setpoint = cmd.setpoint;
        m_fresh = true;
    }
}

void ClosedLoop::force()
{
    if (m_cascade.armed()) {
        m_cascade.armTransition(false);
    }
    m_fresh = false;
    m_permitted = false;
}

void ClosedLoop::sampleFailed()
{
    force();
    m_estimator.reset();
}

uint32_t ClosedLoop::advance(TimeUs now)
{
    const uint32_t missed = elapsedUs(now, m_deadline) / m_period_us;
    m_deadline += (missed + 1U) * m_period_us;
    return missed;
}

int16_t ClosedLoop::step(int32_t count, TimeUs now)
{
    const float dt_s = static_cast<float>(sinceUs(now, m_last_step)) * 1.0e-6F;
    m_last_step = now;
    if (m_params.encoder_invert) {
        count = std::bit_cast<int32_t>(0U - static_cast<uint32_t>(count));
    }
    m_position = velocity_estimator::countsToRadians(count, m_params.counts_per_rev, m_params.gear_ratio);
    const float velocity = m_estimator.update(count, dt_s, m_params.counts_per_rev, m_params.gear_ratio,
                                               m_params.velocity_cutoff);
    if (m_permitted && m_fresh && !m_cascade.armed()) {
        m_cascade.armTransition(true);
    }
    const float duty = m_cascade.step({
        .mode = static_cast<cascade::Mode>(m_mode),
        .position = m_position,
        .velocity = velocity,
        .input = m_setpoint,
        .fresh = m_fresh,
        .dt_s = dt_s,
        .duty_limit = m_params.duty_limit,
        .velocity_limit = m_params.velocity_limit,
    });
    // The cascade's mode switch takes a holding step before using a fresh
    // command. Keep the receipt for the next tick if it has not used it yet.
    m_fresh = m_fresh && m_cascade.waiting;
    const float output = std::clamp(duty, -m_params.motor_duty_cap, m_params.motor_duty_cap);
    return link::dutyToWire(m_params.motor_invert ? -output : output);
}

link::ClosedLoopState ClosedLoop::state() const
{
    return {m_position, m_estimator.estimate(), m_cascade.duty, m_cascade.velocity_target, m_cascade.waiting,
            telemetry(m_cascade.vel), telemetry(m_cascade.pos)};
}

} // namespace drivelink::aux_common
