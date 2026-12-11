#include "doctest.h"

#include "drivelink/aux_common/channel_bank.hpp"
#include "aux_test/fake_hal.hpp"
#include "aux_test/test_boards.hpp"

using namespace aux_test;
using Log = std::vector<std::string>;

namespace {

// ch0 and ch3 motors at 20 kHz on TIM1 (50 µs period), ch1 servo, ch2 encoder.
constexpr uint16_t kTimeoutMs = 20;

Plan makePlan()
{
    Plan plan;
    const auto resp = checkConfigure(
        stmBoard(),
        request({motor(0x08, 0x10, 20000, 1), servo(0x06, 50, 3, hw::kNoUnit), encoder(0x00, 0x01, 0, 2), motor(0x09, 0x11, 20000, 1)}, 1, kTimeoutMs),
        plan);
    REQUIRE(resp.accepted());
    return plan;
}

link::CyclicCommand command(uint16_t arm_gen, uint16_t force_mask, int16_t duty0 = 0, uint16_t servo_out = 0,
                            uint16_t servo_fallback = 0, int16_t duty3 = 0)
{
    link::CyclicCommand c;
    c.arm_gen = arm_gen;
    c.epoch = 1;
    c.force_mask = force_mask;
    c.channels[0].duty = duty0;
    c.channels[1].output_us = servo_out;
    c.channels[1].fallback_us = servo_fallback;
    c.channels[3].duty = duty3;
    return c;
}

constexpr uint16_t kAllForced = 0b1001;

struct Fixture {
    FakeHal hal;
    ChannelBank bank{hal};

    void start(TimeUs now = 0)
    {
        bank.start(makePlan(), now);
        hal.take();
    }

    /// Feed and apply one command, as the link does for a valid frame.
    Log send(const link::CyclicCommand &c, TimeUs now)
    {
        bank.feed(now, c.arm_gen);
        bank.apply(c, now);
        bank.poll(now);
        return hal.take();
    }
};

} // namespace

TEST_CASE("closed loop: control ticks, fresh commands, reversal and watchdog share the motor path")
{
    FakeHal hal;
    ChannelBank bank(hal);
    Plan plan;
    REQUIRE(checkConfigure(stmBoard(), request({closedLoop(0x08, 0x10, 0x00, 0x01, 1000, link::Telemetry::Basic, 1, 2)}), plan).accepted());
    const std::array params{closedLoopParams()};
    bank.start(plan, 0, params);
    CHECK(hal.take() == Log{"motorOpen 0", "encoderOpen 0"});
    CHECK(bank.nextControlDeadline(0) == 1000U);

    link::CyclicCommand cmd;
    cmd.arm_gen = 1;
    cmd.channels[0].closed_loop = {link::ControlMode::OpenLoop, 0.5F, 0};
    bank.feed(500, cmd.arm_gen);
    bank.apply(cmd, 500);
    bank.serviceControl(1000);
    CHECK(hal.take().empty());

    cmd.channels[0].closed_loop.counter = 1;
    bank.apply(cmd, 1100);
    bank.serviceControl(1999);
    CHECK(hal.take().empty());
    bank.serviceControl(2000);
    CHECK(hal.take() == Log{"enable 1", "motorWrite 0 16384 f"});
    cmd.channels[0].closed_loop = {link::ControlMode::OpenLoop, -0.5F, 2};
    bank.apply(cmd, 2100);
    bank.serviceControl(3000);
    CHECK(hal.take() == Log{"motorWrite 0 0 f"});
    bank.poll(3049);
    CHECK(hal.take().empty());
    bank.poll(3050);
    CHECK(hal.take() == Log{"motorWrite 0 16384 r"});

    bank.poll(20500);
    CHECK(hal.take() == Log{"motorWrite 0 0 r", "enable 0"});
    CHECK(bank.watchdogTripped());
    bank.feed(20600, cmd.arm_gen);
    bank.apply(cmd, 20600);
    bank.serviceControl(20600);
    CHECK(hal.take().empty());
    CHECK(bank.controlTiming().missed == 16U);
    CHECK(bank.controlTiming().max_lateness_us == 16600U);
    ++cmd.arm_gen;
    bank.feed(20700, cmd.arm_gen);
    bank.apply(cmd, 20700);
    bank.serviceControl(21000);
    CHECK(hal.take().empty());
    cmd.channels[0].closed_loop.counter = 3;
    bank.apply(cmd, 21500);
    bank.serviceControl(22000);
    CHECK(hal.take() == Log{"enable 1", "motorWrite 0 16384 r"});
}

TEST_CASE("closed loop: fault and force invalidate the command and an encoder open rolls back PWM")
{
    FakeHal hal;
    ChannelBank bank(hal);
    Plan plan;
    REQUIRE(checkConfigure(stmBoard(), request({closedLoop(0x08, 0x10, 0x00, 0x01, 1000, link::Telemetry::Basic, 1, 2)}), plan).accepted());
    const std::array params{closedLoopParams()};
    hal.fail_encoder_open[0] = true;
    bank.start(plan, 0, params);
    CHECK(hal.take() == Log{"motorOpen 0", "encoderOpen 0", "motorClose 0"});
    CHECK(bank.faultMask() == 1U);
    bank.stop();
    CHECK(hal.take().empty());

    hal.fail_encoder_open[0] = false;
    bank.start(plan, 0, params);
    hal.take();
    link::CyclicCommand cmd;
    cmd.channels[0].closed_loop = {link::ControlMode::OpenLoop, 0.5F, 1};
    bank.apply(cmd, 500);
    bank.serviceControl(1000);
    CHECK(hal.take() == Log{"enable 1", "motorWrite 0 16384 f"});
    cmd.force_mask = 1;
    bank.apply(cmd, 1100);
    CHECK(hal.take() == Log{"motorWrite 0 0 f", "enable 0"});
    cmd.force_mask = 0;
    bank.apply(cmd, 1500);
    bank.serviceControl(2000);
    CHECK(hal.take().empty());
    cmd.channels[0].closed_loop.counter = 2;
    bank.apply(cmd, 2100);
    bank.serviceControl(3000);
    CHECK(hal.take() == Log{"enable 1", "motorWrite 0 16384 f"});

    hal.fail_sample[0] = true;
    bank.serviceControl(4000);
    CHECK(hal.take() == Log{"motorWrite 0 0 f", "enable 0"});
    CHECK(bank.faultMask() == 1U);
    hal.fail_sample[0] = false;
    bank.serviceControl(5000);
    CHECK(bank.faultMask() == 0U);
    bank.apply(cmd, 5100);
    bank.serviceControl(6000);
    CHECK(hal.take().empty());
}

TEST_CASE("channels: start opens every channel with its output off")
{
    Fixture f;
    f.bank.start(makePlan(), 0);
    CHECK(f.hal.take() == Log{"motorOpen 0", "servoOpen 1", "encoderOpen 2", "motorOpen 3"});
    CHECK(f.bank.configured());
    CHECK(f.bank.faultMask() == 0);
    CHECK_FALSE(f.bank.driverEnabled());
    CHECK_FALSE(f.bank.anyMotorReleased());
    CHECK(f.bank.watchdog().enabled());
}

TEST_CASE("channels: forced motors stay off, a servo needs a nonzero output")
{
    Fixture f;
    f.start();
    CHECK(f.send(command(1, kAllForced, 16384), 1000).empty());
    CHECK_FALSE(f.bank.driverEnabled());
    CHECK(f.send(command(1, kAllForced, 16384, 1500, 1400), 2000) == Log{"servoWrite 1 1500"});
    CHECK(f.send(command(1, kAllForced, 16384, 1500, 1400), 3000).empty()); // only on change
    CHECK(f.send(command(1, kAllForced, 0, 0, 1400), 4000) == Log{"servoWrite 1 0"});
}

TEST_CASE("channels: releasing a motor switches the enable on first, forcing it off last")
{
    Fixture f;
    f.start();
    CHECK(f.send(command(1, 0b1000, 16384), 1000) == Log{"enable 1", "motorWrite 0 16384 f"});
    CHECK(f.bank.anyMotorReleased());
    CHECK(f.send(command(1, 0b1000, 32767), 1100) == Log{"motorWrite 0 32767 f"});
    CHECK(f.send(command(1, kAllForced, 32767), 1200) == Log{"motorWrite 0 0 f", "enable 0"});
    CHECK_FALSE(f.bank.anyMotorReleased());
}

TEST_CASE("channels: the enable stays on while any motor is released")
{
    Fixture f;
    f.start();
    CHECK(f.send(command(1, 0, 100, 0, 0, 200), 1000) ==
          Log{"enable 1", "motorWrite 0 100 f", "motorWrite 3 200 f"});
    CHECK(f.send(command(1, 0b0001, 100, 0, 0, 200), 2000) == Log{"motorWrite 0 0 f"});
    CHECK(f.bank.driverEnabled());
    CHECK(f.send(command(1, 0b1001, 100, 0, 0, 200), 3000) == Log{"motorWrite 3 0 f", "enable 0"});
}

TEST_CASE("channels: a released motor at zero duty keeps the enable on")
{
    Fixture f;
    f.start();
    CHECK(f.send(command(1, 0b1000, 0), 1000) == Log{"enable 1"});
    CHECK(f.bank.anyMotorReleased());
}

TEST_CASE("channels: the reversal rule holds zero for one PWM period")
{
    Fixture f;
    f.start();
    f.send(command(1, 0b1000, 16384), 1000);
    // Sign change at 2000: zero now, DIR and duty no earlier than 2050.
    CHECK(f.send(command(1, 0b1000, -16384), 2000) == Log{"motorWrite 0 0 f"});
    CHECK(f.send(command(1, 0b1000, -8000), 2030).empty()); // commands meanwhile wait
    f.bank.poll(2049);
    CHECK(f.hal.take().empty());
    f.bank.poll(2050);
    CHECK(f.hal.take() == Log{"motorWrite 0 8000 r"}); // the latest command's duty
    CHECK(f.send(command(1, 0b1000, -8000), 2060).empty());
}

TEST_CASE("channels: a reversal also completes on the next command")
{
    Fixture f;
    f.start();
    f.send(command(1, 0b0001, 0, 0, 0, 1000), 1000);
    CHECK(f.send(command(1, 0b0001, 0, 0, 0, -1000), 10'000) == Log{"motorWrite 3 0 f"});
    CHECK(f.send(command(1, 0b0001, 0, 0, 0, -1000), 10'049).empty());
    CHECK(f.send(command(1, 0b0001, 0, 0, 0, -1000), 10'050) == Log{"motorWrite 3 1000 r"});
}

TEST_CASE("channels: after start the first output waits one PWM period")
{
    Fixture f;
    f.start(5000);
    // DIR is unknown after the reopen: even a forward duty waits.
    CHECK(f.send(command(1, 0b1000, 16384), 5010) == Log{"enable 1"});
    f.bank.poll(5049);
    CHECK(f.hal.take().empty());
    f.bank.poll(5050);
    CHECK(f.hal.take() == Log{"motorWrite 0 16384 f"});
}

TEST_CASE("channels: a trip cancels a pending reversal")
{
    Fixture f;
    f.start();
    f.send(command(1, 0b1000, 16384), 1000);
    CHECK(f.send(command(1, 0b1000, -16384), 2000) == Log{"motorWrite 0 0 f"});
    f.bank.poll(2000 + kTimeoutMs * 1000);
    CHECK(f.hal.take() == Log{"enable 0"});
    f.bank.poll(2000 + kTimeoutMs * 1000 + 100);
    CHECK(f.hal.take().empty());
}

TEST_CASE("channels: a reversal wait across the u32 time wrap")
{
    Fixture f;
    const TimeUs t0 = 0xFFFF'FF00U;
    f.start(t0);
    f.send(command(1, 0b1000, 16384), t0 + 100);
    CHECK(f.send(command(1, 0b1000, -16384), t0 + 230) == Log{"motorWrite 0 0 f"}); // 0xFFFFFFE6
    f.bank.poll(t0 + 279); // wrapped past 0, 49 µs later
    CHECK(f.hal.take().empty());
    f.bank.poll(t0 + 280);
    CHECK(f.hal.take() == Log{"motorWrite 0 16384 r"});
}

namespace {

/// Commands every 16 ms (inside the 20 ms timeout) from `from` for `span` µs.
void idle(Fixture &f, const link::CyclicCommand &c, TimeUs from, uint32_t span)
{
    for (uint32_t t = 0; t < span; t += 16000U) {
        f.send(c, from + t);
    }
}

// Past 2^31 µs (~36 min) a raw span reads as "not yet" (time.hpp); a zero
// older than that must still count as settled.
constexpr uint32_t kLongIdleUs = 0x9000'0000U; // ~40 min

} // namespace

TEST_CASE("channels: the first drive after a long forced idle is immediate")
{
    Fixture f;
    f.start(1000);
    idle(f, command(1, kAllForced), 1000, kLongIdleUs);
    const TimeUs t = 1000 + kLongIdleUs;
    CHECK(f.send(command(1, 0b1000, 16384), t) == Log{"enable 1", "motorWrite 0 16384 f"});
}

TEST_CASE("channels: a reversal after a long zero is immediate")
{
    Fixture f;
    f.start();
    f.send(command(1, 0b1000, 16384), 1000);
    f.send(command(1, 0b1000, 0), 2000);
    idle(f, command(1, 0b1000, 0), 2016, kLongIdleUs);
    const TimeUs t = 2016 + kLongIdleUs;
    CHECK(f.send(command(1, 0b1000, -16384), t) == Log{"motorWrite 0 16384 r"});
}

TEST_CASE("channels: a zero that settled starts over when the output drives again")
{
    Fixture f;
    f.start();
    f.send(command(1, 0b1000, 16384), 1000); // the first drive waits a period
    f.bank.poll(1050);
    f.hal.take();
    // Driving, then a reversal: the new zero holds a whole period again.
    CHECK(f.send(command(1, 0b1000, -16384), 5000) == Log{"motorWrite 0 0 f"});
    f.bank.poll(5049);
    CHECK(f.hal.take().empty());
    f.bank.poll(5050);
    CHECK(f.hal.take() == Log{"motorWrite 0 16384 r"});
}

TEST_CASE("channels: back to the old sign during the wait needs no DIR change")
{
    Fixture f;
    f.start();
    f.send(command(1, 0b1000, 16384), 1000);
    CHECK(f.send(command(1, 0b1000, -16384), 2000) == Log{"motorWrite 0 0 f"});
    CHECK(f.send(command(1, 0b1000, 4000), 2010) == Log{"motorWrite 0 4000 f"});
    f.bank.poll(3000);
    CHECK(f.hal.take().empty()); // the abandoned reversal never applies
}

TEST_CASE("channels: a reversal from rest after the period is immediate")
{
    Fixture f;
    f.start();
    f.send(command(1, 0b1000, 16384), 1000);
    f.send(command(1, 0b1000, 0), 2000);
    CHECK(f.send(command(1, 0b1000, -16384), 2050) == Log{"motorWrite 0 16384 r"});
}

TEST_CASE("channels: forcing during a reversal cancels it")
{
    Fixture f;
    f.start();
    f.send(command(1, 0b1000, 16384), 1000);
    f.send(command(1, 0b1000, -16384), 2000);
    CHECK(f.send(command(1, kAllForced, -16384), 2010) == Log{"enable 0"});
    f.bank.poll(5000);
    CHECK(f.hal.take().empty());
}

TEST_CASE("channels: a watchdog trip forces motors, drops the enable, servos to fallback")
{
    Fixture f;
    f.start();
    f.send(command(3, 0, 16384, 1500, 1200, -500), 1000);
    f.bank.poll(1000 + kTimeoutMs * 1000 - 1);
    CHECK(f.hal.take().empty());
    f.bank.poll(1000 + kTimeoutMs * 1000);
    CHECK(f.hal.take() == Log{"motorWrite 0 0 f", "motorWrite 3 0 r", "enable 0", "servoWrite 1 1200"});
    CHECK(f.bank.watchdogTripped());
    CHECK(f.bank.watchdogTrips() == 1);
    CHECK_FALSE(f.bank.anyMotorReleased());

    // Frames resume with the same generation: servos follow, motors don't.
    CHECK(f.send(command(3, 0, 16384, 1500, 1200, -500), 30'000) == Log{"servoWrite 1 1500"});
    CHECK(f.bank.watchdogTripped());
    CHECK_FALSE(f.bank.driverEnabled());

    // A newer generation releases the motors.
    CHECK(f.send(command(4, 0, 16384, 1500, 1200, -500), 31'000) ==
          Log{"enable 1", "motorWrite 0 16384 f", "motorWrite 3 500 r"});
    CHECK_FALSE(f.bank.watchdogTripped());
}

TEST_CASE("channels: a servo with fallback 0 stops on a trip")
{
    Fixture f;
    f.start();
    f.send(command(1, kAllForced, 0, 1500, 0), 1000);
    f.bank.poll(1000 + kTimeoutMs * 1000);
    CHECK(f.hal.take() == Log{"servoWrite 1 0"});
}

TEST_CASE("channels: a new START keeps the latch; dropping the config clears it")
{
    Fixture f;
    f.start();
    f.send(command(5, 0, 100), 0);
    f.bank.poll(kTimeoutMs * 1000);
    REQUIRE(f.bank.watchdogTripped());

    f.bank.start(makePlan(), 50'000);
    CHECK(f.bank.watchdogTripped());
    f.hal.take();
    CHECK(f.send(command(5, 0, 100), 51'000).empty()); // still forced

    f.bank.stop();
    CHECK_FALSE(f.bank.watchdogTripped());
    f.bank.start(makePlan(), 60'000);
    f.hal.take();
    // A rebooted DriveLink's generation restarts low.
    CHECK(f.send(command(0, 0, 100), 61'000) == Log{"enable 1", "motorWrite 0 100 f"});
}

TEST_CASE("channels: stop closes everything with outputs off")
{
    Fixture f;
    f.start();
    f.send(command(1, 0, 100, 1500), 1000);
    f.bank.stop();
    CHECK(f.hal.take() == Log{"motorWrite 0 0 f", "enable 0", "motorClose 0", "servoClose 1", "encoderClose 2",
                              "motorClose 3"});
    CHECK_FALSE(f.bank.configured());
    CHECK_FALSE(f.bank.watchdog().enabled());
    // Commands while unconfigured drive nothing.
    CHECK(f.send(command(2, 0, 100, 1500), 2000).empty());
    f.bank.poll(10'000'000);
    CHECK(f.hal.take().empty());
}

TEST_CASE("channels: start replaces a running configuration")
{
    Fixture f;
    f.start();
    f.send(command(1, 0, 100), 1000);
    f.bank.start(makePlan(), 2000);
    CHECK(f.hal.take() == Log{"motorWrite 0 0 f", "enable 0", "motorClose 0", "servoClose 1", "encoderClose 2",
                              "motorClose 3", "motorOpen 0", "servoOpen 1", "encoderOpen 2", "motorOpen 3"});
    CHECK_FALSE(f.bank.anyMotorReleased());
}

TEST_CASE("channels: a channel that fails to open holds its fault bit and stays off")
{
    Fixture f;
    f.hal.fail_open[0] = true;
    f.hal.fail_open[2] = true;
    f.hal.counts[2] = 99;
    f.start();
    CHECK(f.bank.faultMask() == 0b0101);
    for (TimeUs t = 1000; t < 5000; t += 1000) {
        CHECK(f.send(command(1, 0b1000, 100), t).empty()); // only motor 0 released: no enable
        CHECK(f.bank.faultMask() == 0b0101);
    }
    CHECK_FALSE(f.bank.anyMotorReleased());
    link::CyclicState state;
    state.channels[2].count = 5;
    f.bank.readState(state);
    CHECK(state.channels[2].count == 0);

    f.bank.stop();
    CHECK(f.hal.take() == Log{"servoClose 1", "motorClose 3"}); // never-opened channels aren't closed
    f.hal.fail_open = {};
    f.bank.start(makePlan(), 10'000);
    CHECK(f.bank.faultMask() == 0);
}

TEST_CASE("channels: encoders read their counts")
{
    Fixture f;
    f.start();
    f.hal.counts[2] = -123456;
    link::CyclicState state;
    state.channels[0].count = 7; // not an encoder: untouched
    f.bank.readState(state);
    CHECK(state.channels[2].count == -123456);
    CHECK(state.channels[0].count == 7);
}
