#pragma once

#include "pid_kernel.hpp"

#include <array>
#include <cstdint>

/// The cascade of `controller.cascade_pid` as a pure library: the mode
/// switch with bumpless transfer, the hold until a fresh command, the limits
/// and the two PID kernels. DriveLink's controller wraps it in core bindings;
/// the aux controller's closed-loop channels build the same source. Pure
/// C++20: no hardware, RTOS, core, logging or allocation.
namespace cascade {

/// The control mode. The values are `controller.cascade_pid`'s `mode` enum.
enum class Mode : uint8_t { OpenLoop = 0, Velocity = 1, Position = 2 };

/// The inputs of one step. `input` is the setpoint of the active mode
/// (duty, velocity or position); `fresh` says that a command for that input
/// arrived after the last mode change or arm transition (DriveLink: an input
/// receipt newer than the boundary; the aux: a command counter change).
struct Step {
    Mode mode = Mode::OpenLoop;
    float position = 0;     ///< measured, rad
    float velocity = 0;     ///< measured, rad/s
    float input = 0;        ///< the active mode's setpoint
    bool fresh = false;     ///< a command for `input` is newer than the boundary
    float dt_s = 0;         ///< seconds since the previous step
    float duty_limit = 1;   ///< symmetric, >= 0
    float velocity_limit = 100; ///< symmetric, >= 0
};

/// One cascade. Gains and PID state are the public `vel` and `pos` kernels
/// (position feeds velocity, velocity feeds duty); `duty`, `velocity_target`
/// and `waiting` are the outputs of the last step. The owner calls every
/// method from one task.
class Cascade {
public:
    pid::Kernel vel, pos;
    float duty = 0;            ///< the commanded duty of the last step
    float velocity_target = 0; ///< the velocity PID's setpoint of the last step
    bool waiting = true;       ///< holding until a fresh command

    /// One control step. @return the duty to drive (also `duty`).
    float step(const Step &s);

    /// An arm transition: clears both PIDs and the holds; the next step
    /// re-initializes duty and velocity to zero and position to the
    /// measurement. Disarmed, every step drives zero.
    void armTransition(bool armed);

    /// The mode param changed. Armed, the next step captures the current
    /// feedback, holds the previous duty within the limits and presets both
    /// integrators without derivative kick; either way it waits for a fresh
    /// command. The caller moves its own freshness boundary.
    void modeChanged();

    /// The `reset_integrators` action: both PID histories.
    void resetIntegrators() { vel.reset(); pos.reset(); }

    bool armed() const { return m_armed; }

private:
    std::array<float, 3> m_hold{};
    bool m_armed = false;
    bool m_reset_pending = true;
    bool m_switch_pending = false;
};

} // namespace cascade
