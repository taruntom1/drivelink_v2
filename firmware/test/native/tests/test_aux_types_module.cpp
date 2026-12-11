// The aux raw-I/O types end to end in a Core: bus.sim, link.aux,
// actuator.aux_pwm_dir, feedback.aux_quadrature, actuator.aux_servo_pwm and a
// controller.cascade_pid, on one real-time loop. What the simulated aux
// drives and counts is read and set through simChannel()/setSimEncoder().
// Ticks run through Loop::runTick, so the real-time guard covers them; the
// clock is the real one.

#include "doctest.h"

#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <functional>
#include <thread>
#include <vector>

#include "bus_sim.hpp"
#include "core/core.hpp"
#include "core/persistence.hpp"
#include "core_os/clock.hpp"
#include "core_os/native_boot.hpp"
#include "core_os/native_diag.hpp"
#include "core_os/native_task.hpp"
#include "core_os/realtime.hpp"
#include "diag_table.hpp"
#include "drivelink/protocol/core_codec.hpp"
#include "drivelink/protocol/gen/type_actuator_aux_pwm_dir.hpp"
#include "drivelink/protocol/gen/type_actuator_aux_servo_pwm.hpp"
#include "drivelink/protocol/gen/type_bus_sim.hpp"
#include "drivelink/protocol/gen/type_controller_aux_cascade_pid.hpp"
#include "drivelink/protocol/gen/type_controller_cascade_pid.hpp"
#include "drivelink/protocol/gen/type_feedback_aux_quadrature.hpp"
#include "drivelink/protocol/gen/type_link_aux.hpp"
#include "drivelink/protocol/gen/type_loop.hpp"
#include "mod_aux_link/engine.hpp"
#include "mod_aux_link/module.hpp"
#include "mod_aux_link/types.hpp"
#include "mod_motor/modules.hpp"

namespace {

namespace defs = drivelink::protocol::defs;
namespace codes = defs::diag::codes;
namespace la = defs::link_aux;
namespace bs = defs::bus_sim;
namespace lp = defs::loop;
namespace pwm = defs::actuator_aux_pwm_dir;
namespace quad = defs::feedback_aux_quadrature;
namespace srv = defs::actuator_aux_servo_pwm;
namespace aux_pid = defs::controller_aux_cascade_pid;
namespace local_pid = defs::controller_cascade_pid;
using mod_aux_link::LinkState;
using mod_bus::sim::SimChannelState;

constexpr uint8_t kLink = la::kTypeId, kBus = bs::kTypeId, kPwm = pwm::kTypeId, kQuad = quad::kTypeId,
                  kServo = srv::kTypeId, kPid = 0x20;
constexpr float kTwoPi = 6.28318530717958647692F;
// The simulated aux's channels, in start (layout) order.
constexpr uint8_t kMotorCh = 0, kEncoderCh = 1, kServoCh = 2;

struct Manual {
    Manual()
    {
        core_os::native::setManualScheduling(true);
        core_os::native::resetRecordedDiag();
        core_os::native::resetBootInfo();
        core_os::native::setFirmwareVersion({0, 7, 1});
    }
    ~Manual()
    {
        core_os::native::setManualScheduling(false);
        core_os::native::resetRecordedDiag();
        core_os::native::setFirmwareVersion({});
    }
};

struct Options {
    uint8_t transport = 1; ///< bus.sim: 1 SPI, 2 I2C
    uint8_t servo_pin = 5;
    std::vector<core::ParamPair> pwm_extra{}, quad_extra{}, servo_extra{}, pid_extra{};
    uint32_t motor_node = defs::wiringRef(la::kTypeId, 0); ///< 0: unwired
    bool expect_failed = false; ///< some instance fails start: no command group
    bool closed_loop = false;
};

/// Loop 0 (100 Hz, real-time): bus.sim, link.aux (node 0, or 0x08 on I2C;
/// timeout 200 ms against desktop scheduler delays), the three aux types on
/// pins 1/2, 3/4 and 5, and a cascade_pid on the motor and encoder. A
/// command group carries the controller's duty, velocity and position and
/// the servo's position.
struct Fixture {
    Manual manual;
    core_os::KvStore store;
    core::Core c{core::CoreConfig{}};
    std::array<const core::ModuleType *, 7> types{&mod_bus::sim::kBusSimType, &mod_aux_link::kAuxLinkType,
                                                  mod_aux_link::kAuxTypes[0], mod_aux_link::kAuxTypes[1],
                                                  mod_aux_link::kAuxTypes[2], mod_motor::kTypes[0],
                                                  &mod_aux_link::kAuxCascadePidType};
    uint8_t node_id = 0;
    bool closed_loop = false;

    explicit Fixture(const Options &o = {})
    {
        closed_loop = o.closed_loop;
        node_id = o.transport == 2 ? 0x08 : 0;
        const uint32_t node = defs::wiringRef(kLink, 0);
        std::vector<core::persist::StoredInstance> layout(7);
        const uint8_t type_ids[]{defs::kLoopTypeId, kBus, kLink, kPwm, kQuad, kServo, kPid};
        const char *labels[]{"loop0", "bus", "aux0", "motor", "enc", "servo", "pid"};
        for (size_t i = 0; i < layout.size(); ++i) {
            layout[i].type_id = type_ids[i];
            layout[i].loop = i == 0 ? core::kNoLoop : 0;
            std::snprintf(layout[i].label, sizeof(layout[i].label), "%s", labels[i]);
        }
        layout[0].pairs = {{lp::kRateHz, 100}, {lp::kRealtime, 1}};
        layout[1].pairs = {{bs::kTransport, o.transport}};
        layout[2].pairs = {{la::kBus, defs::wiringRef(kBus, 0)}, {la::kNodeId, node_id}, {la::kTimeoutMs, 200}};
        layout[3].pairs = {{pwm::kNode, o.motor_node}, {pwm::kPwmPin, 1}, {pwm::kDirPin, 2}, {pwm::kUnit, 0}};
        layout[4].pairs = {{quad::kNode, node}, {quad::kPinA, 3}, {quad::kPinB, 4}, {quad::kUnit, 0},
                           {quad::kVelocityCutoff, defs::f32Bits(0.F)}};
        layout[5].pairs = {{srv::kNode, node}, {srv::kPwmPin, o.servo_pin}, {srv::kUnit, 0}, {srv::kLedcTimer, 0}};
        layout[6].pairs = {{1, defs::wiringRef(kPwm, 0)}, {2, defs::wiringRef(kQuad, 0)},
                           {32, defs::f32Bits(.12F)}, {33, defs::f32Bits(.8F)},
                           {48, defs::f32Bits(3.F)}, {49, defs::f32Bits(2.F)}};
        layout[3].pairs.insert(layout[3].pairs.end(), o.pwm_extra.begin(), o.pwm_extra.end());
        layout[4].pairs.insert(layout[4].pairs.end(), o.quad_extra.begin(), o.quad_extra.end());
        layout[5].pairs.insert(layout[5].pairs.end(), o.servo_extra.begin(), o.servo_extra.end());
        layout[6].pairs.insert(layout[6].pairs.end(), o.pid_extra.begin(), o.pid_extra.end());
        if (closed_loop) {
            layout.resize(4);
            layout[0].pairs = {{lp::kRateHz, 100}, {lp::kRealtime, o.transport == 1 ? 1U : 0U}};
            layout[3].type_id = aux_pid::kTypeId;
            layout[3].pairs = {{aux_pid::kNode, node}, {aux_pid::kPwmPin, 1}, {aux_pid::kDirPin, 2},
                               {aux_pid::kPinA, 3}, {aux_pid::kPinB, 4}, {aux_pid::kMotorUnit, 0},
                               {aux_pid::kEncoderUnit, 0}, {aux_pid::kVelKp, defs::f32Bits(.5F)}};
        }
        REQUIRE(core::persist::saveConfig(store, 1, layout, {}).ok());
        REQUIRE(c.init(types).ok());
        REQUIRE(c.boot(core::prepareBoot(store, drivelink::hwcaps::kBoardEsp32s3Devkit)).ok());
        if (o.expect_failed) {
            REQUIRE(c.start().ok());
            return;
        }
        REQUIRE_FALSE(c.instancesFailed());
        const auto pid = closed_loop ? aux_pid::kTypeId : kPid;
        std::array<core::Ref, 4> inputs{{{pid, 0, 514}, {pid, 0, 512}, {pid, 0, 513}, {kServo, 0, srv::kPositionSp}}};
        REQUIRE(c.groups().stageConfig(core::GroupKind::Command, 0, 0, 1,
                                       std::span(inputs).first(closed_loop ? 3 : 4)).ok());
        c.loop(0).runTick(1);
        REQUIRE(c.groups().complete(core::GroupKind::Command, 0, 0).ok());
        REQUIRE(c.start().ok());
    }

    void tick(unsigned n = 1)
    {
        for (unsigned i = 0; i < n; ++i) {
            c.loop(0).runTick(1);
        }
    }

    bool tickUntil(const std::function<bool()> &done, int max_ticks = 600)
    {
        for (int i = 0; i < max_ticks; ++i) {
            if (done()) {
                return true;
            }
            tick();
        }
        return done();
    }

    /// Tick about every millisecond until `done`, for at most `ms` of real
    /// time: for what the aux times on the real clock (a reversal's zero
    /// period), which back-to-back ticks can outrun.
    bool tickUntilFor(const std::function<bool()> &done, int ms)
    {
        const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
        while (std::chrono::steady_clock::now() < until) {
            if (done()) {
                return true;
            }
            tick();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return done();
    }

    LinkState linkState() const { return static_cast<LinkState>(bits(kLink, la::kState)); }
    bool toCyclic() { return tickUntil([&] { return linkState() == LinkState::Cyclic; }); }

    /// Tick for `ms` of real time, about every 5 ms.
    void tickFor(int ms)
    {
        const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
        while (std::chrono::steady_clock::now() < until) {
            tick();
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
    }

    /// Bring the link back after a lost link: cyclic, the fault acknowledged.
    void recover()
    {
        REQUIRE(set(kBus, bs::kLossPermille, 0).ok());
        REQUIRE(toCyclic());
        tick(3);
        c.monitor(core_os::nowUs());
        (void)c.acknowledgeFault();
        tick();
    }

    uint32_t bits(uint8_t type, uint16_t id) const
    {
        const auto *r = c.findRecord(type, 0);
        REQUIRE(r != nullptr);
        REQUIRE(r->object != nullptr);
        const auto i = r->itemIndex(id);
        REQUIRE(i != core::detail::kNoItem);
        return core::loadValue(r->desc->items[i].type, r->bindings[i].ptr);
    }
    float f32(uint8_t type, uint16_t id) const { return defs::f32FromBits(bits(type, id)); }
    int32_t count() const { return static_cast<int32_t>(bits(kQuad, quad::kCount)); }

    SimChannelState sim(uint8_t channel) const
    {
        SimChannelState s;
        REQUIRE(mod_bus::sim::simChannel(node_id, channel, s));
        return s;
    }
    /// The motor duty the simulated aux drives now, in [-1, 1].
    float simDuty() const
    {
        const SimChannelState s = sim(kMotorCh);
        const float magnitude = static_cast<float>(s.motor_magnitude) / 32767.F;
        return s.motor_reverse ? -magnitude : magnitude;
    }

    core::Status set(uint8_t type, uint16_t id, uint32_t value)
    {
        const core::SetEntry entry{{type, 0, id}, value};
        uint32_t applied = 0;
        core::PendingSet pending;
        const auto st = c.params().stage({&entry, 1}, {&applied, 1}, pending);
        if (!st.ok()) {
            return st;
        }
        tick();
        return c.params().complete(pending, 0);
    }

    bool send(float duty, float velocity = 0, float position = 0, float servo = 0)
    {
        std::array<uint8_t, 24> bytes{};
        drivelink::protocol::wire::Writer w(bytes.data(), bytes.size());
        w.appendU8(drivelink::protocol::core_wire::kVersion);
        w.appendU8(1);
        w.appendU16Le(0);
        const std::array inputs{duty, velocity, position, servo};
        for (const float value : std::span(inputs).first(closed_loop ? 3 : 4)) {
            w.appendU32Le(defs::f32Bits(value));
        }
        return c.groups().receiveCommand(0, {bytes.data(), w.size()}, core_os::nowUs() + 1);
    }

    void arm()
    {
        const core::Status st = c.arm();
        INFO("arm: result ", static_cast<int>(st.result), " detail ", static_cast<int>(st.detail));
        REQUIRE(st.ok());
        tick();
    }

    core::Instance &instance(uint8_t type) { return *c.findRecord(type, 0)->object; }
};

bool active(defs::diag::Code code, uint8_t instance = 0)
{
    auto &table = core_os::native::diagTable();
    const auto slot = table.resolve(code.slot, instance);
    if (slot >= diag::detail::kRuntimeSlots) {
        return code.disarms ? core_os::diagDisarmsActive() : core_os::diagBlocksArm();
    }
    return (table.read(slot).state & diag::protocol::kStateActive) != 0;
}

} // namespace

TEST_CASE("aux types: their channels in layout order, cyclic on SPI and I2C, forced until ARM")
{
    for (const uint8_t transport : {uint8_t{1}, uint8_t{2}}) {
        CAPTURE(transport);
        Fixture f(Options{.transport = transport});
        CHECK(f.c.arm().detail == core::Detail::BlocksArm); // LinkDown
        REQUIRE(f.toCyclic());
        f.tick();
        CHECK_FALSE(active(codes::link_aux::kLinkDown));
        CHECK_FALSE(active(codes::actuator_aux_pwm_dir::kConfigRejected));
        CHECK_FALSE(active(codes::feedback_aux_quadrature::kConfigRejected));
        CHECK_FALSE(active(codes::actuator_aux_servo_pwm::kConfigRejected));
        const SimChannelState m = f.sim(kMotorCh), e = f.sim(kEncoderCh), s = f.sim(kServoCh);
        CHECK(m.open);
        CHECK(m.cls == 1U);
        CHECK(e.cls == 2U);
        CHECK(s.cls == 3U);
        CHECK(m.motor_magnitude == 0U);
        CHECK(s.servo_pulse_us == 0U); // stop_pwm while disarmed
        CHECK(f.bits(kPwm, pwm::kForced) == 1U);
        f.arm();
        CHECK(f.bits(kPwm, pwm::kForced) == 0U);
        REQUIRE(f.send(.5F));
        REQUIRE(f.tickUntil([&] { return f.simDuty() > .49F; }, 10));
        CHECK(f.simDuty() == doctest::Approx(.5F).epsilon(.001));
        f.c.disarm();
        f.tick(3);
        CHECK(f.bits(kPwm, pwm::kForced) == 1U);
        CHECK(f.simDuty() == 0.F);
    }
}

TEST_CASE("aux types: the motor's duty cap and its reversal tick reach the aux")
{
    Fixture f(Options{.pwm_extra = {{pwm::kDutyLimit, defs::f32Bits(.4F)}}});
    REQUIRE(f.toCyclic());
    f.arm();
    REQUIRE(f.send(.8F));
    REQUIRE(f.tickUntil([&] { return f.simDuty() > .39F; }, 10));
    CHECK(f.simDuty() == doctest::Approx(.4F).epsilon(.001));
    CHECK(f.f32(kPwm, pwm::kAppliedDuty) == doctest::Approx(.4F));
    // A reversal: one zero tick on DriveLink, then the other sign.
    REQUIRE(f.send(-.8F));
    f.tick();
    CHECK(f.f32(kPwm, pwm::kAppliedDuty) == 0.F);
    REQUIRE(f.send(-.8F));
    f.tick();
    CHECK(f.f32(kPwm, pwm::kAppliedDuty) == doctest::Approx(-.4F));
    // The aux holds the zero for one PWM period on its own clock first.
    REQUIRE(f.tickUntilFor([&] { return f.simDuty() < -.39F; }, 100));
    CHECK(f.sim(kMotorCh).motor_reverse);
    f.c.disarm();
    f.tick();
}

TEST_CASE("aux types: the monitor's stop forces the aux motor and holds until re-ARM")
{
    Fixture f;
    REQUIRE(f.toCyclic());
    f.arm();
    REQUIRE(f.send(.3F));
    REQUIRE(f.tickUntil([&] { return f.simDuty() > .29F; }, 10));
    SUBCASE("a direct emergencyStop")
    {
        {
            core_os::RealtimeScope rt(true);
            f.instance(kPwm).emergencyStop();
        }
        // Commands still arrive and the core is armed: the force bit holds.
        REQUIRE(f.send(.3F));
        f.tick(2);
        CHECK(f.simDuty() == 0.F);
        CHECK(f.bits(kPwm, pwm::kForced) == 1U);
        f.c.disarm();
        f.tick();
        f.arm();
        REQUIRE(f.send(.3F));
        REQUIRE(f.tickUntil([&] { return f.simDuty() > .29F; }, 10));
    }
    SUBCASE("a stalled loop: the monitor forces it, and the aux's watchdog stops it")
    {
        const auto base = core_os::nowUs();
        f.c.monitor(base);
        {
            core_os::RealtimeScope rt(true);
            f.c.monitor(base + 40000); // 3 periods + 5 ms at 100 Hz: stalled
        }
        CHECK(f.c.armStatus() == core::ArmStatus::Fault);
        CHECK(f.bits(kPwm, pwm::kForced) == 0U); // the loop never ran: only the force bit moved
        // Past the aux's 200 ms watchdog (its timers run at bus.sim's tick)
        // and DriveLink's own timeout: the resumed loop finds the link lost.
        std::this_thread::sleep_for(std::chrono::milliseconds(250));
        f.tick();
        CHECK(f.simDuty() == 0.F);
        f.tick(3);
        CHECK(f.simDuty() == 0.F);
        CHECK(f.bits(kPwm, pwm::kForced) == 1U);
        f.c.monitor(core_os::nowUs());
        REQUIRE(f.c.acknowledgeFault().ok());
        REQUIRE(f.tickUntil([&] { return f.linkState() == LinkState::Cyclic && !active(codes::link_aux::kLinkLost); }));
    }
}

TEST_CASE("aux types: servo output and its watchdog fallback reach the aux")
{
    for (const uint32_t mode : {1U, 0U}) { // hold_park, stop_pwm
        CAPTURE(mode);
        Fixture f(Options{.servo_extra = {{srv::kDisarmMode, mode}, {srv::kParkPosition, defs::f32Bits(0.F)}}});
        REQUIRE(f.toCyclic());
        f.tick(3);
        // Disarmed: the park pulse in hold_park, no pulses in stop_pwm.
        CHECK(f.sim(kServoCh).servo_pulse_us == (mode == 1U ? 1500U : 0U));
        f.arm();
        REQUIRE(f.send(0, 0, 0, .5F));
        const auto expected = static_cast<int>(std::lround(1500.0 + .5 / (kTwoPi / 4.0) * 500.0));
        REQUIRE(f.tickUntil([&] { return std::abs(f.sim(kServoCh).servo_pulse_us - expected) <= 1; }, 10));
        // No frame reaches the aux any more: past its 200 ms watchdog it
        // falls back to the park pulse (hold_park) or stops (stop_pwm).
        REQUIRE(f.set(kBus, bs::kLossPermille, 1000).ok());
        f.tickFor(350);
        CHECK(f.sim(kServoCh).servo_pulse_us == (mode == 1U ? 1500U : 0U));
        CHECK(f.c.armStatus() != core::ArmStatus::Armed); // LinkLost disarmed DriveLink
        f.recover();
    }
}

TEST_CASE("aux types: encoder counts with measured timing, lost cycles and an aux reset")
{
    Fixture f(Options{.quad_extra = {{quad::kCountsPerRev, defs::f32Bits(1000.F)}}});
    REQUIRE(f.toCyclic());
    REQUIRE(mod_bus::sim::setSimEncoder(f.node_id, kEncoderCh, 250));
    REQUIRE(f.tickUntil([&] { return f.count() == 250; }, 10));
    CHECK(f.f32(kQuad, quad::kPosition) == doctest::Approx(.25F * kTwoPi));
    CHECK_FALSE(active(codes::feedback_aux_quadrature::kReadFailed));

    // Lost cycles keep the count and raise nothing.
    REQUIRE(f.set(kBus, bs::kLossPermille, 200).ok());
    const uint32_t lost = f.bits(kLink, la::kLostCycles);
    REQUIRE(mod_bus::sim::setSimEncoder(f.node_id, kEncoderCh, 300));
    REQUIRE(f.tickUntil([&] { return f.count() == 300; }, 40));
    f.tick(20);
    CHECK(f.bits(kLink, la::kLostCycles) > lost);
    CHECK(std::isfinite(f.f32(kQuad, quad::kVelocity)));
    CHECK_FALSE(active(codes::feedback_aux_quadrature::kReadFailed));
    REQUIRE(f.set(kBus, bs::kLossPermille, 0).ok());

    // The aux vanishes and comes back freshly booted, its count at 0: the
    // count continues from 300.
    REQUIRE(f.set(kBus, bs::kPresentMask, 0).ok());
    f.tick(3);
    REQUIRE(f.set(kBus, bs::kPresentMask, 0xFFFF).ok());
    REQUIRE(f.tickUntil([&] { return f.bits(kLink, la::kResetCount) == 1U; }, 50));
    REQUIRE(f.toCyclic());
    f.tick(3);
    CHECK(f.count() == 300);
    CHECK(f.sim(kEncoderCh).encoder_count == 0);
    REQUIRE(mod_bus::sim::setSimEncoder(f.node_id, kEncoderCh, 100));
    REQUIRE(f.tickUntil([&] { return f.count() == 400; }, 10));
    CHECK(f.f32(kQuad, quad::kPosition) == doctest::Approx(.4F * kTwoPi));
}

TEST_CASE("aux types: a channel the aux refuses raises ConfigRejected and blocks ARM")
{
    Fixture f(Options{.servo_pin = 30}); // bus.sim's board has GPIO 1..18
    REQUIRE(f.tickUntil([&] { return active(codes::actuator_aux_servo_pwm::kConfigRejected); }));
    CHECK_FALSE(active(codes::actuator_aux_pwm_dir::kConfigRejected));
    CHECK(active(codes::link_aux::kLinkDown));
    CHECK((f.bits(kLink, la::kLastRefusal) >> 8U) == mod_aux_link::refusal::kChannel);
    CHECK(f.c.arm().detail == core::Detail::BlocksArm);
    f.tick(200); // held down and refused again: never cyclic
    CHECK(f.linkState() != LinkState::Cyclic);
    CHECK(active(codes::actuator_aux_servo_pwm::kConfigRejected));
}

TEST_CASE("aux types: an unwired node or an unset pin fails start with its stage")
{
    Fixture f(Options{.servo_pin = defs::kNoGpio, .motor_node = 0, .expect_failed = true});
    const auto stage = [](defs::diag::Code code) {
        for (const auto &r : core_os::native::recordedReports()) {
            if (r.code.source == code.source && r.code.code == code.code) {
                return static_cast<int64_t>(r.arg0);
            }
        }
        return int64_t{-1};
    };
    CHECK(stage(codes::actuator_aux_servo_pwm::kInitFailed) == 1);
    CHECK(stage(codes::actuator_aux_pwm_dir::kInitFailed) == 2);
    CHECK(f.c.findRecord(kQuad, 0)->state == core::InstanceState::Running);
    // The node runs with the encoder's channel alone.
    REQUIRE(f.toCyclic());
    f.tick(2);
    CHECK(f.sim(kMotorCh).cls == 2U); // channel 0 is the encoder now
}

TEST_CASE("aux types: cascade_pid closes a velocity loop through the aux on a plant")
{
    Fixture f(Options{.quad_extra = {{quad::kCountsPerRev, defs::f32Bits(1440.F)}}});
    REQUIRE(f.toCyclic());
    REQUIRE(f.set(kPid, 16, 1).ok()); // velocity mode
    f.arm();
    // A first-order motor on the real clock: 10 rad/s per unit duty, tau 0.1 s.
    double velocity = 0, position = 0;
    int64_t last = core_os::nowUs();
    const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(2500);
    while (std::chrono::steady_clock::now() < until) {
        REQUIRE(f.send(0, 2.F));
        f.tick();
        const int64_t now = core_os::nowUs();
        const double dt = static_cast<double>(now - last) * 1e-6;
        last = now;
        velocity += (10.0 * f.simDuty() - velocity) * std::min(dt / .1, 1.0);
        position += velocity * dt;
        REQUIRE(mod_bus::sim::setSimEncoder(f.node_id, kEncoderCh,
                                            static_cast<int32_t>(std::lround(position * 1440.0 / kTwoPi))));
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    CHECK(velocity == doctest::Approx(2).epsilon(.15));
    CHECK(f.f32(kQuad, quad::kVelocity) == doctest::Approx(2).epsilon(.2));
    f.c.disarm();
    f.tick();
    CHECK(f.simDuty() == 0.F);
}

TEST_CASE("aux cascade: the shared controller descriptors agree")
{
    CHECK(aux_pid::kDesc.emergency_stop);
    CHECK(defs::runsIn(aux_pid::kDesc, defs::LoopClass::Realtime));
    CHECK(defs::runsIn(aux_pid::kDesc, defs::LoopClass::NonRealtime));
    for (const auto &local : local_pid::kDesc.items) {
        if (local.ref) {
            continue;
        }
        CAPTURE(local.name);
        const auto *aux = defs::findItem(aux_pid::kDesc, local.id);
        REQUIRE(aux != nullptr);
        CHECK(std::string_view(aux->name) == local.name);
        CHECK(std::string_view(aux->unit) == local.unit);
        CHECK(aux->kind == local.kind);
        CHECK(aux->type == local.type);
        CHECK(aux->flags == local.flags);
        CHECK(aux->has_min == local.has_min);
        CHECK(aux->has_max == local.has_max);
        CHECK(aux->min_bits == local.min_bits);
        CHECK(aux->max_bits == local.max_bits);
        CHECK(aux->default_bits == local.default_bits);
        CHECK(aux->runs_in == local.runs_in);
        REQUIRE(aux->enum_values.size() == local.enum_values.size());
        for (size_t i = 0; i < local.enum_values.size(); ++i) {
            CHECK(aux->enum_values[i].value == local.enum_values[i].value);
            CHECK(std::string_view(aux->enum_values[i].name) == local.enum_values[i].name);
        }
    }
}

TEST_CASE("aux cascade: fresh receipts, gain acknowledgement and a live disarmed layout change")
{
    for (const uint8_t transport : {uint8_t{1}, uint8_t{2}}) {
        CAPTURE(transport);
        Fixture f(Options{.transport = transport, .closed_loop = true});
        constexpr auto type = aux_pid::kTypeId;
        const auto ready = [&] { return f.bits(type, aux_pid::kParamsPending) == 0U; };
        CHECK_FALSE(ready());
        REQUIRE(f.tickUntilFor(ready, 1500));
        CHECK(f.sim(kMotorCh).cls == static_cast<uint8_t>(mod_aux_link::link::ChannelClass::ClosedLoop));
        CHECK(f.bits(type, aux_pid::kStateAgeUs) < 100000U);

        f.arm();
        REQUIRE(f.send(.3F, 1.F));
        REQUIRE(f.tickUntilFor([&] { return f.simDuty() > .29F; }, 150));
        REQUIRE(f.set(type, aux_pid::kMode, 1U).ok());
        f.tickFor(25);
        CHECK(f.bits(type, aux_pid::kWaitingForCommand) == 1U);
        CHECK(f.f32(type, aux_pid::kVelocityTarget) == 0.F);
        REQUIRE(f.send(0.F, 1.F));
        REQUIRE(f.tickUntilFor([&] { return f.f32(type, aux_pid::kVelocityTarget) == 1.F; }, 150));
        CHECK(f.f32(type, aux_pid::kVelPTerm) == 0.F); // basic telemetry
        REQUIRE(f.set(type, aux_pid::kVelKp, defs::f32Bits(.25F)).ok());
        CHECK_FALSE(ready());
        REQUIRE(f.tickUntilFor(ready, 150));
        CHECK_FALSE(f.set(type, aux_pid::kTelemetry, 1U).ok());

        f.c.disarm();
        f.tick();
        REQUIRE(f.set(type, aux_pid::kTelemetry, 1U).ok());
        REQUIRE(f.set(type, aux_pid::kControlHz, 500U).ok());
        CHECK_FALSE(ready());
        REQUIRE(f.tickUntilFor(ready, 1500));
        f.arm();
        f.tickFor(25);
        CHECK(f.simDuty() == 0.F);
        REQUIRE(f.send(0.F, 1.F));
        REQUIRE(f.tickUntilFor([&] { return f.f32(type, aux_pid::kVelPTerm) == .25F; }, 150));
    }
}

TEST_CASE("aux cascade: the core watchdog sets force before the loop runs")
{
    Fixture f(Options{.closed_loop = true});
    REQUIRE(f.toCyclic());
    f.arm();
    REQUIRE(f.send(.3F));
    REQUIRE(f.tickUntilFor([&] { return f.simDuty() > .29F; }, 150));
    const auto now = core_os::nowUs();
    f.c.monitor(now);
    f.c.monitor(now + 250000);
    CHECK(f.c.armStatus() == core::ArmStatus::Fault);

    // Run only the node's exchange, with its still-armed generation. The core
    // loop has yet to observe the disarm. Only the emergency callback can set force.
    auto *node = static_cast<mod_aux_link::Node *>(f.instance(kLink).queryInterface(mod_aux_link::kNodeInterface));
    REQUIRE(node != nullptr);
    node->engine().poll(now);
    node->engine().startExchange(now);
    CHECK(f.simDuty() == 0.F);
}
