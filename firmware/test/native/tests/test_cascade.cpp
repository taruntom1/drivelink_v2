// cascade: the pure control logic behind controller.cascade_pid, on its own.
// The controller's own behaviour through the core is test_motor_modules.cpp.

#include "doctest.h"

#include "cascade.hpp"

#include <cmath>
#include <limits>

namespace {

using cascade::Cascade;
using cascade::Mode;
using cascade::Step;

Step at(Mode mode, float position, float velocity, float input, bool fresh, float dt = .001F)
{
    return Step{.mode = mode, .position = position, .velocity = velocity, .input = input, .fresh = fresh,
                .dt_s = dt, .duty_limit = .5F, .velocity_limit = 10.F};
}

Cascade armed()
{
    Cascade c;
    c.vel.kp = 2.F; c.vel.ki = 5.F;
    c.pos.kp = 3.F;
    c.armTransition(true);
    return c;
}

} // namespace

TEST_CASE("cascade: disarmed, every step drives zero")
{
    Cascade c;
    CHECK(c.step(at(Mode::OpenLoop, 0, 0, .3F, true)) == 0);
    CHECK(c.duty == 0);
    CHECK(c.waiting);
    CHECK_FALSE(c.armed());
}

TEST_CASE("cascade: open loop holds until a fresh command, then follows it within the duty limit")
{
    Cascade c = armed();
    CHECK(c.step(at(Mode::OpenLoop, 1, 0, .3F, false)) == 0); // not fresh: the held zero
    CHECK(c.waiting);
    CHECK(c.step(at(Mode::OpenLoop, 1, 0, .3F, true)) == doctest::Approx(.3F));
    CHECK_FALSE(c.waiting);
    CHECK(c.step(at(Mode::OpenLoop, 1, 0, .9F, true)) == doctest::Approx(.5F)); // capped
    CHECK(c.step(at(Mode::OpenLoop, 1, 0, -.9F, true)) == doctest::Approx(-.5F));
    CHECK(c.velocity_target == 0);
    // A stale input after a fresh one keeps the last held value.
    CHECK(c.step(at(Mode::OpenLoop, 1, 0, .1F, false)) == doctest::Approx(-.5F));
}

TEST_CASE("cascade: velocity mode drives the velocity PID toward the clamped setpoint")
{
    Cascade c = armed();
    const float duty = c.step(at(Mode::Velocity, 0, 1, 20.F, true));
    CHECK(c.velocity_target == doctest::Approx(10.F)); // velocity_limit
    CHECK(duty == doctest::Approx(.5F));               // 2 * 9 saturates at the duty limit
    CHECK(c.vel.error == doctest::Approx(9.F));
}

TEST_CASE("cascade: position mode feeds the velocity loop from the position PID")
{
    Cascade c = armed();
    (void)c.step(at(Mode::Position, 1, 0, 2.F, true));
    CHECK(c.pos.error == doctest::Approx(1.F));
    CHECK(c.velocity_target == doctest::Approx(3.F)); // kp 3 * error 1, within the limit
    CHECK(c.vel.error == doctest::Approx(3.F));
}

TEST_CASE("cascade: arming holds position at the measurement until a fresh command")
{
    Cascade c = armed();
    (void)c.step(at(Mode::Position, 4, 0, 99.F, false));
    CHECK(c.waiting);
    CHECK(c.pos.error == 0); // holding the measured 4, not the stale 99
}

TEST_CASE("cascade: an armed mode change is bumpless and waits a step even for a fresh command")
{
    Cascade c = armed();
    REQUIRE(c.step(at(Mode::OpenLoop, 0, 2, .3F, true)) == doctest::Approx(.3F));
    c.modeChanged();
    CHECK(c.waiting);
    // The switch step: the previous duty, held within the limits; the PIDs
    // preset so the next velocity step continues from it.
    CHECK(c.step(at(Mode::Velocity, 0, 2, 7.F, true)) == doctest::Approx(.3F));
    CHECK(c.waiting);
    CHECK(c.velocity_target == doctest::Approx(2.F)); // the measured velocity
    // Still not fresh: holding the measured velocity keeps the duty.
    CHECK(c.step(at(Mode::Velocity, 0, 2, 7.F, false)) == doctest::Approx(.3F));
    // Fresh: the new setpoint.
    (void)c.step(at(Mode::Velocity, 0, 2, 7.F, true));
    CHECK_FALSE(c.waiting);
    CHECK(c.velocity_target == doctest::Approx(7.F));
}

TEST_CASE("cascade: a mode change while disarmed only waits")
{
    Cascade c;
    c.modeChanged();
    c.armTransition(true);
    CHECK(c.step(at(Mode::Velocity, 0, 0, 1.F, false)) == 0);
    CHECK(c.waiting);
}

TEST_CASE("cascade: a nonfinite measurement drives zero and resets both PIDs")
{
    Cascade c = armed();
    (void)c.step(at(Mode::Velocity, 0, 0, 5.F, true));
    REQUIRE(c.vel.primed);
    CHECK(c.step(at(Mode::Velocity, 0, std::numeric_limits<float>::quiet_NaN(), 5.F, true)) == 0);
    CHECK_FALSE(c.vel.primed);
    CHECK(c.step(at(Mode::Velocity, std::numeric_limits<float>::infinity(), 0, 5.F, true)) == 0);
}

TEST_CASE("cascade: resetIntegrators clears both PID histories; disarm clears everything")
{
    Cascade c = armed();
    (void)c.step(at(Mode::Velocity, 0, 0, .1F, true)); // unsaturated: 2 * .1 < .5
    (void)c.step(at(Mode::Velocity, 0, 0, .1F, true));
    REQUIRE(c.vel.i != 0);
    c.resetIntegrators();
    CHECK(c.vel.i == 0); CHECK(c.pos.i == 0); CHECK_FALSE(c.vel.primed);
    c.armTransition(false);
    CHECK(c.duty == 0); CHECK(c.waiting);
    CHECK(c.step(at(Mode::Position, 0, 0, 1.F, true)) == 0);
}

TEST_CASE("cascade: re-arming clears both integrators; at rest the position hold drives exactly zero")
{
    // The host motor smoke's re-arm check can't be exact (its mock plant
    // still creeps after the watchdog stop); this is the exact one.
    Cascade c = armed();
    c.pos.ki = 2.F;
    (void)c.step(at(Mode::Position, 0, 0, .05F, true)); // primes; small error, unsaturated
    for (int i = 0; i < 20; ++i) { (void)c.step(at(Mode::Position, 0, 0, .05F, false)); }
    REQUIRE(c.vel.i != 0); REQUIRE(c.pos.i != 0);
    c.armTransition(false);
    (void)c.step(at(Mode::Position, .02F, 0, .05F, false));
    c.armTransition(true);
    for (int i = 0; i < 3; ++i) {
        CHECK(c.step(at(Mode::Position, .02F, 0, .05F, false)) == 0);
        CHECK(c.vel.i == 0); CHECK(c.pos.i == 0);
        CHECK(c.waiting); CHECK(c.velocity_target == 0);
    }
}
