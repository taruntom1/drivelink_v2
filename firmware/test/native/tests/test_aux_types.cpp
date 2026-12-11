// The aux backends (mod_aux_link/backends.hpp) against the engine rig: an
// AuxLinkEngine and aux_common's LinkSlave on a FakeBus (aux_link_rig.hpp).
// The shared logic above them is covered by the Phase 3 suites
// (test_motor_hardware.cpp, test_servo_module.cpp); the aux types end to end
// on bus.sim are in test_aux_types_module.cpp.

#include "doctest.h"

#include <atomic>
#include <cmath>
#include <limits>
#include <memory>
#include <vector>

#include "aux_link_rig.hpp"
#include "core_os/native_diag.hpp"
#include "diag_table.hpp"
#include "drivelink/protocol/gen/diag_codes.hpp"
#include "mod_aux_link/backends.hpp"

namespace {

using namespace aux_link_test;
namespace codes = drivelink::protocol::defs::diag::codes;

constexpr uint8_t kInstance = 7;

bool active(const drivelink::protocol::defs::diag::Code &code, uint8_t instance = kInstance)
{
    auto &table = core_os::native::diagTable();
    const auto slot = table.resolve(code.slot, instance);
    if (slot >= diag::detail::kRuntimeSlots) {
        return table.safetyOverflowActive(code, instance);
    }
    return (table.read(slot).state & diag::protocol::kStateActive) != 0;
}

std::shared_ptr<std::atomic<bool>> alive() { return std::make_shared<std::atomic<bool>>(true); }

/// The rig's I2C board: motor 0 (pins 1, 2), encoder 1 (3, 4), servo 2 (5).
struct Backends {
    explicit Backends(std::vector<link::ChannelConfig> channels = channelsFor(link::Transport::I2c))
        : rig(aux_test::espBoard(), channels),
          motor(rig.engine, life, 0, codes::actuator_aux_pwm_dir::kConfigRejected, kInstance),
          encoder(rig.engine, life, 1, codes::feedback_aux_quadrature::kConfigRejected, kInstance),
          servo(rig.engine, life, 2, 50, codes::actuator_aux_servo_pwm::kConfigRejected, kInstance)
    {
    }

    link::CyclicCommand command()
    {
        link::CyclicCommand c;
        link::Layout layout;
        for (const link::ChannelConfig &ch : channelsFor(link::Transport::I2c)) {
            layout.add(ch.cls);
        }
        REQUIRE(rig.adapter.lastCommand(c, layout, rig.node));
        return c;
    }

    /// One tick, as the loop runs it: poll, the module ticks, exchanges.
    mod_motor::hw::QuadratureSample tickRead()
    {
        rig.engine.poll(rig.now());
        encoder.poll();
        mod_motor::hw::QuadratureSample s{.count = 0, .time_us = rig.now(), .fresh = true};
        last_read = encoder.read(s);
        rig.engine.startExchange(rig.now());
        rig.bus.advanceAndPoll(kPeriodUs, kPeriodUs);
        return s;
    }

    std::shared_ptr<std::atomic<bool>> life = alive();
    Rig rig;
    AuxPwmDirOutput motor;
    AuxQuadratureCounter encoder;
    AuxServoOutput servo;
    core_os::Err last_read = core_os::kOk;
};

} // namespace

TEST_CASE("aux backends: the motor's duty slot and force bit")
{
    core_os::native::resetRecordedDiag();
    Backends b;
    REQUIRE(b.rig.toCyclic());
    b.rig.tick();
    CHECK((b.command().force_mask & 0x1U) != 0U); // created forced
    CHECK(b.command().channels[0].duty == 0);

    CHECK(b.motor.releaseForce() == core_os::kOk);
    CHECK(b.motor.write(0.5F) == core_os::kOk);
    b.rig.tick();
    CHECK((b.command().force_mask & 0x1U) == 0U);
    CHECK(b.command().channels[0].duty == 16384);
    CHECK(b.motor.write(-1.F) == core_os::kOk);
    b.rig.tick();
    CHECK(b.command().channels[0].duty == -32767);
    CHECK(b.motor.forceLow() == core_os::kOk);
    b.rig.tick();
    CHECK((b.command().force_mask & 0x1U) != 0U);

    CHECK(AuxPwmDirOutput::wireDuty(2.F) == 32767);
    CHECK(AuxPwmDirOutput::wireDuty(-2.F) == -32767);
    CHECK(AuxPwmDirOutput::wireDuty(std::numeric_limits<float>::quiet_NaN()) == 0);
    CHECK(AuxPwmDirOutput::wireDuty(1.F / 32767.F) == 1);
}

TEST_CASE("aux backends: a channel fault bit is a write or read error")
{
    core_os::native::resetRecordedDiag();
    Backends b;
    b.rig.hal.fail_open[0] = true; // the motor and encoder fail to open on the aux
    b.rig.hal.fail_open[1] = true;
    REQUIRE(b.rig.toCyclic());
    b.rig.tick();
    REQUIRE(b.rig.tickUntil([&] { return b.rig.engine.channelFault(0); }, 10));
    CHECK(b.motor.write(0.F) != core_os::kOk);
    CHECK(b.rig.engine.channelFault(1));
    b.tickRead();
    CHECK(b.last_read != core_os::kOk);
    // The servo opened: no fault, and its writes succeed.
    CHECK_FALSE(b.rig.engine.channelFault(2));
    CHECK(b.servo.writeDuty(1229) == core_os::kOk);
    CHECK(b.servo.stop() == core_os::kOk);

    // The aux reboots: the bits belong to the old session and clear with it.
    b.rig.bootAux(identity(0x2002));
    REQUIRE(b.rig.tickUntil([&] { return b.rig.engine.state() != LinkState::Cyclic; }, 2000));
    CHECK_FALSE(b.rig.engine.channelFault(0));
    CHECK_FALSE(b.rig.engine.channelFault(1));
    CHECK_FALSE(b.rig.engine.reading(1).fault);
    CHECK(b.motor.write(0.F) == core_os::kOk);
}

TEST_CASE("aux backends: the encoder's measured samples, stale on a lost cycle")
{
    core_os::native::resetRecordedDiag();
    Backends b;
    CHECK(b.encoder.timing() == mod_motor::hw::SampleTiming::Measured);
    // Before the link is cyclic nothing is fresh.
    CHECK_FALSE(b.tickRead().fresh);
    REQUIRE(b.rig.toCyclic());
    b.rig.hal.counts[1] = 500;
    b.tickRead();
    b.tickRead();
    mod_motor::hw::QuadratureSample s = b.tickRead();
    REQUIRE(s.fresh);
    CHECK(b.last_read == core_os::kOk);
    CHECK(s.count == 500);
    CHECK_FALSE(s.restart);
    CHECK(s.time_us == b.rig.engine.reading(1).sample_us);
    const int64_t t0 = s.time_us;
    // The aux answers with the reply it prepared at the previous exchange:
    // a new count arrives a tick or two later.
    b.rig.hal.counts[1] = 600;
    REQUIRE(b.rig.tickUntil([&] { s = b.tickRead(); return s.fresh && s.count == 600; }, 5));
    CHECK(s.time_us > t0);

    // A lost cycle: the next tick's poll has no new sample.
    b.rig.bus.injectNext({aux_test::BusFault::Kind::DropReply});
    b.tickRead();
    s = b.tickRead();
    CHECK_FALSE(s.fresh);
    CHECK(b.last_read == core_os::kOk);
}

TEST_CASE("aux backends: the encoder count continues across an aux reset")
{
    core_os::native::resetRecordedDiag();
    Backends b;
    REQUIRE(b.rig.toCyclic());
    b.rig.hal.counts[1] = -1000;
    REQUIRE(b.rig.tickUntil([&] { return b.tickRead().fresh && b.rig.engine.reading(1).count == -1000; }, 10));

    // The aux reboots; its count restarts near zero.
    b.rig.hal.counts[1] = 3;
    b.rig.bootAux(identity(0x2002));
    mod_motor::hw::QuadratureSample s;
    REQUIRE(b.rig.tickUntil(
        [&] {
            s = b.tickRead();
            return s.fresh && s.restart;
        },
        2000));
    CHECK(s.count == -1000); // the first count after the reset continues the last
    CHECK(b.rig.engine.resetCount() == 1U);
    // Later motion adds to it.
    b.rig.hal.counts[1] = 53;
    REQUIRE(b.rig.tickUntil([&] { s = b.tickRead(); return s.fresh && s.count != -1000; }, 10));
    CHECK(s.count == -950);
    CHECK_FALSE(s.restart);
}

TEST_CASE("aux backends: the encoder count continues across a new configuration")
{
    // A new CONFIGURE without a reboot (a disarmed timeout_ms change) reopens
    // the channel on the aux: only the epoch tells the backend.
    core_os::native::resetRecordedDiag();
    Backends b;
    REQUIRE(b.rig.toCyclic());
    b.rig.hal.counts[1] = 400;
    REQUIRE(b.rig.tickUntil([&] { return b.tickRead().fresh && b.rig.engine.reading(1).count == 400; }, 10));
    const uint16_t first = b.rig.engine.epoch();

    b.rig.hal.counts[1] = 7; // the reopened channel counts from near zero
    b.rig.engine.setTiming(kPeriodUs, static_cast<uint16_t>(b.rig.engine.effectiveTimeoutMs() + 20U));
    mod_motor::hw::QuadratureSample s;
    REQUIRE(b.rig.tickUntil(
        [&] {
            s = b.tickRead();
            return s.fresh && s.restart;
        },
        2000));
    CHECK(b.rig.engine.epoch() != first);
    CHECK(b.rig.engine.resetCount() == 0U); // no reboot
    CHECK(s.count == 400);
    b.rig.hal.counts[1] = 17;
    REQUIRE(b.rig.tickUntil([&] { s = b.tickRead(); return s.fresh && s.count != 400; }, 10));
    CHECK(s.count == 410);
    CHECK_FALSE(s.restart);
}

TEST_CASE("aux backends: servo pulses in microseconds, output and fallback apart")
{
    core_os::native::resetRecordedDiag();
    CHECK(AuxServoOutput::ticksToUs(0, 50) == 0);
    CHECK(AuxServoOutput::ticksToUs(1229, 50) == 1500);  // 1229 / 16384 of 20 ms
    CHECK(AuxServoOutput::ticksToUs(16383, 50) == 19999);
    CHECK(AuxServoOutput::ticksToUs(8192, 333) == 1502); // half of 3003 µs
    CHECK(AuxServoOutput::ticksToUs(100, 0) == 0);

    Backends b;
    REQUIRE(b.rig.toCyclic());
    CHECK(b.servo.resolutionBits() == 14U);
    b.servo.setFallback(1229);
    CHECK(b.servo.writeDuty(1638) == core_os::kOk);
    b.rig.tick();
    CHECK(b.command().channels[2].output_us == 2000);
    CHECK(b.command().channels[2].fallback_us == 1500);
    CHECK(b.servo.stop() == core_os::kOk);
    b.rig.tick();
    CHECK(b.command().channels[2].output_us == 0);
    CHECK(b.command().channels[2].fallback_us == 1500);
    CHECK(b.servo.writeDuty(mod_servo::hw::kMaxDutyTicks + 1U) != core_os::kOk);
}

TEST_CASE("aux backends: ConfigRejected follows the channel's CONFIGURE result")
{
    core_os::native::resetRecordedDiag();
    // The servo's pin does not exist on the aux: it refuses the channel.
    std::vector<link::ChannelConfig> channels = channelsFor(link::Transport::I2c);
    channels[2] = aux_test::servo(0x30);
    Backends b(channels);
    b.motor.poll();
    b.servo.poll();
    CHECK_FALSE(active(codes::actuator_aux_servo_pwm::kConfigRejected));
    REQUIRE(b.rig.tickUntil([&] { return b.rig.engine.channelResult(2) != link::ConfigResult::Ok; }, 600));
    b.motor.poll();
    b.encoder.poll();
    b.servo.poll();
    CHECK(active(codes::actuator_aux_servo_pwm::kConfigRejected));
    CHECK_FALSE(active(codes::actuator_aux_pwm_dir::kConfigRejected));
    CHECK_FALSE(active(codes::feedback_aux_quadrature::kConfigRejected));
    CHECK(b.rig.engine.state() != LinkState::Cyclic);
    b.servo.poll(); // raised once, held
    CHECK(active(codes::actuator_aux_servo_pwm::kConfigRejected));
}

TEST_CASE("aux backends: ConfigRejected clears when destroyed")
{
    core_os::native::resetRecordedDiag();
    std::vector<link::ChannelConfig> channels = channelsFor(link::Transport::I2c);
    channels[0] = aux_test::motor(0x31, 2);
    auto b = std::make_unique<Backends>(channels);
    REQUIRE(b->rig.tickUntil([&] { return b->rig.engine.channelResult(0) != link::ConfigResult::Ok; }, 600));
    b->motor.poll();
    CHECK(active(codes::actuator_aux_pwm_dir::kConfigRejected));
    b.reset();
    CHECK_FALSE(active(codes::actuator_aux_pwm_dir::kConfigRejected));
}

TEST_CASE("aux backends: nothing touches the engine once the node is gone")
{
    core_os::native::resetRecordedDiag();
    Backends b;
    REQUIRE(b.rig.toCyclic());
    CHECK(b.motor.releaseForce() == core_os::kOk);
    CHECK(b.motor.write(0.25F) == core_os::kOk);
    CHECK(b.servo.writeDuty(1229) == core_os::kOk);
    b.servo.setFallback(1229);
    // The node is destroyed first (layout order); the servo logic's
    // destructor still stops its output: these must be no-ops.
    b.life->store(false);
    CHECK(b.servo.stop() == core_os::kOk);
    CHECK(b.servo.writeDuty(1638) == core_os::kOk);
    b.servo.setFallback(0);
    CHECK(b.motor.forceLow() == core_os::kOk);
    CHECK(b.motor.write(1.F) == core_os::kOk);
    CHECK_FALSE(b.tickRead().fresh);
    b.rig.tick();
    const link::CyclicCommand c = b.command();
    CHECK((c.force_mask & 0x1U) == 0U);
    CHECK(c.channels[0].duty == 8192);
    CHECK(c.channels[2].output_us == 1500);
    CHECK(c.channels[2].fallback_us == 1500);
}
