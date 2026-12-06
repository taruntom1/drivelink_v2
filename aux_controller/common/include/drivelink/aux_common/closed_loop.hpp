#pragma once

#include "cascade.hpp"
#include "velocity_estimator.hpp"
#include "drivelink/aux_common/time.hpp"
#include "drivelink/protocol/aux_link/cyclic.hpp"
#include "drivelink/protocol/aux_link/session.hpp"

namespace drivelink::aux_common {

namespace link = drivelink::protocol::aux_link;

/// One closed-loop channel's clock, command boundary and control state. The
/// bank owns the hardware and applies the returned duty through its motor path.
class ClosedLoop {
public:
    void start(uint16_t hz, TimeUs now, const link::ClosedLoopParams &params);
    void setParams(const link::ClosedLoopParams &params);
    void resetIntegrators() { m_cascade.resetIntegrators(); }
    void accept(const link::ClosedLoopCommand &cmd, uint16_t arm_gen, bool permitted);
    void force();
    void sampleFailed();
    bool active() const { return m_cascade.armed(); }

    bool scheduled() const { return m_period_us != 0U; }
    TimeUs deadline() const { return m_deadline; }
    /// Move to the next deadline without replaying any missed steps.
    uint32_t advance(TimeUs now);
    int16_t step(int32_t count, TimeUs now);
    link::ClosedLoopState state() const;

private:
    cascade::Cascade m_cascade;
    velocity_estimator::VelocityEstimator m_estimator;
    link::ClosedLoopParams m_params;
    link::ControlMode m_mode = link::ControlMode::OpenLoop;
    uint32_t m_counter = 0;
    uint32_t m_period_us = 0;
    TimeUs m_deadline = 0;
    TimeUs m_last_step = 0;
    uint16_t m_arm_gen = 0;
    float m_setpoint = 0;
    float m_position = 0;
    bool m_permitted = false;
    bool m_fresh = false;
};

} // namespace drivelink::aux_common
