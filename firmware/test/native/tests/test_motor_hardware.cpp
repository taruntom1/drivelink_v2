// actuator.pwm_dir and feedback.quadrature against the fake driver backend
// (fake_motor_hw.cpp). Ticks run through Loop::runTick, so the real-time
// guard covers every tick, every arm transition and every driver call in it.
#include "doctest.h"
#include "fake_motor_hw.hpp"
#include "core/core.hpp"
#include "core/persistence.hpp"
#include "core_os/clock.hpp"
#include "core_os/native_boot.hpp"
#include "core_os/native_diag.hpp"
#include "core_os/native_task.hpp"
#include "core_os/realtime.hpp"
#include "diag_table.hpp"
#include "mod_motor/modules.hpp"
#include "mod_motor/shared_logic.hpp"
#include "drivelink/protocol/core_codec.hpp"
#include "drivelink/protocol/gen/type_actuator_pwm_dir.hpp"
#include "drivelink/protocol/gen/type_feedback_quadrature.hpp"
#include "drivelink/protocol/gen/type_loop.hpp"
#include <algorithm>
#include <climits>
#include <cmath>
#include <cstdio>
#include <thread>
#include <vector>

namespace {
namespace defs = drivelink::protocol::defs;
namespace codes = defs::diag::codes;
namespace pwm = defs::actuator_pwm_dir;
namespace quad = defs::feedback_quadrature;
using fake_motor_hw::outputs;
using fake_motor_hw::counters;
constexpr uint8_t kPwm = pwm::kTypeId, kQuad = quad::kTypeId, kPid = 0x20;
constexpr float kTwoPi = 6.28318530717958647692F;

// A second instantiation of each shared logic, as the aux types will be:
// the same items, another backend factory (a fixed PWM frequency; a counter
// with measured timing) and other diag codes.
std::unique_ptr<mod_motor::hw::PwmDirOutput> openTestPwm(core::InstanceContext &ctx, mod_motor::PwmDirHw &hw) {
    if (!ctx.bindParam(pwm::kPwmPin, &hw.pwm_pin) || !ctx.bindParam(pwm::kDirPin, &hw.dir_pin) ||
        !ctx.bindParam(pwm::kPwmFreqHz, &hw.pwm_freq_hz) || !ctx.bindParam(pwm::kUnit, &hw.unit)) { return nullptr; }
    core_os::Err err = 0;
    auto out = mod_motor::hw::openPwmDir(hw.unit, hw.pwm_pin, hw.dir_pin, 12345, err);
    if (!out) { ctx.fail(9, err); }
    return out;
}
std::unique_ptr<mod_motor::hw::QuadratureCounter> openTestQuad(core::InstanceContext &ctx, mod_motor::QuadratureHw &hw) {
    if (!ctx.bindParam(quad::kPinA, &hw.pin_a) || !ctx.bindParam(quad::kPinB, &hw.pin_b) ||
        !ctx.bindParam(quad::kPullup, &hw.pullup) || !ctx.bindParam(quad::kGlitchNs, &hw.glitch_ns) || !ctx.bindParam(quad::kUnit, &hw.unit)) { return nullptr; }
    core_os::Err err = 0;
    fake_motor_hw::next_measured = true;
    auto counter = mod_motor::hw::openQuadrature(hw.unit, hw.pin_a, hw.pin_b, hw.pullup, hw.glitch_ns, err);
    if (!counter) { ctx.fail(9, err); }
    return counter;
}
const mod_motor::PwmDirTraits kTestPwmTraits{
    .invert = pwm::kInvert, .duty_limit = pwm::kDutyLimit, .applied_duty = pwm::kAppliedDuty, .forced = pwm::kForced,
    .driver_fault = codes::actuator_servo_pwm::kDriverFault, .open = openTestPwm};
const mod_motor::QuadratureTraits kTestQuadTraits{
    .counts_per_rev = quad::kCountsPerRev, .gear_ratio = quad::kGearRatio, .velocity_cutoff = quad::kVelocityCutoff,
    .invert = quad::kInvert, .count = quad::kCount, .velocity = quad::kVelocity, .position = quad::kPosition,
    .read_failed = codes::actuator_pwm_dir::kDriverFault, .open = openTestQuad};
core::Instance *makeTestPwm(const core::InstanceConfig &) { return mod_motor::createPwmDir(kTestPwmTraits); }
core::Instance *makeTestQuad(const core::InstanceConfig &) { return mod_motor::createQuadrature(kTestQuadTraits); }
const core::ModuleType kTestPwmType{pwm::kDesc, makeTestPwm};
const core::ModuleType kTestQuadType{quad::kDesc, makeTestQuad};

struct Manual {
    Manual() {
        core_os::native::setManualScheduling(true); core_os::native::resetRecordedDiag();
        core_os::native::resetBootInfo(); fake_motor_hw::reset();
    }
    ~Manual() { core_os::native::setManualScheduling(false); core_os::native::resetRecordedDiag(); }
};

struct Options {
    uint8_t pwm_pin = 4, dir_pin = 5, pin_a = 6, pin_b = 7;
    uint8_t pwm_unit = 0, quad_unit = 0; ///< the MCPWM operator and PCNT unit (D-87)
    bool controller = true;
    core_os::Err pwm_open_error = 0, quadrature_open_error = 0;
    std::vector<core::ParamPair> pwm_extra{}, quadrature_extra{};
    bool measured_counter = false; ///< the fake counter reports its own sample times (aux-like)
    bool test_traits = false;      ///< the second instantiations (kTestPwmType, kTestQuadType)
};

/// loop 0 (1 kHz, real-time), actuator.pwm_dir 0, feedback.quadrature 0 and,
/// optionally, controller.cascade_pid 0 wired to both. The fake plant is a
/// first-order motor: 10 rad/s per unit duty, tau 0.1 s, 1440 counts/rev.
struct Hw {
    Manual manual;
    core_os::KvStore store;
    core::Core c{core::CoreConfig{}};
    std::array<const core::ModuleType *, 3> types{
        mod_motor::kTypes[0], mod_motor::kHardwareTypes[0], mod_motor::kHardwareTypes[1]};
    double plant_velocity = 0, plant_position = 0;

    explicit Hw(Options o = {}) {
        if (o.test_traits) { types[1] = &kTestPwmType; types[2] = &kTestQuadType; }
        std::vector<core::persist::StoredInstance> layout(o.controller ? 4 : 3);
        const uint8_t type_ids[]{defs::kLoopTypeId, kPwm, kQuad, kPid};
        for (size_t i = 0; i < layout.size(); ++i) {
            layout[i].type_id = type_ids[i]; layout[i].instance = 0; layout[i].loop = i == 0 ? 255 : 0;
            std::snprintf(layout[i].label, sizeof(layout[i].label), "h%u", static_cast<unsigned>(i));
        }
        layout[0].pairs = {{1, 1000}, {2, 1}};
        layout[1].pairs = {{pwm::kPwmPin, o.pwm_pin}, {pwm::kDirPin, o.dir_pin}, {pwm::kUnit, o.pwm_unit}};
        layout[2].pairs = {{quad::kPinA, o.pin_a}, {quad::kPinB, o.pin_b}, {quad::kUnit, o.quad_unit}};
        layout[1].pairs.insert(layout[1].pairs.end(), o.pwm_extra.begin(), o.pwm_extra.end());
        layout[2].pairs.insert(layout[2].pairs.end(), o.quadrature_extra.begin(), o.quadrature_extra.end());
        if (o.controller) {
            layout[3].pairs = {{1, uint32_t{kPwm} << 8}, {2, uint32_t{kQuad} << 8},
                {32, defs::f32Bits(.12F)}, {33, defs::f32Bits(.8F)}, {48, defs::f32Bits(3.F)}, {49, defs::f32Bits(2.F)}};
        }
        REQUIRE(core::persist::saveConfig(store, 1, layout, {}).ok());
        fake_motor_hw::fail_next_pwm_open = o.pwm_open_error;
        fake_motor_hw::fail_next_quadrature_open = o.quadrature_open_error;
        fake_motor_hw::next_measured = o.measured_counter;
        REQUIRE(c.init(types).ok()); REQUIRE(c.boot(core::prepareBoot(store, drivelink::hwcaps::kBoardEsp32s3Devkit)).ok());
        if (o.controller && !c.instancesFailed()) {
            std::array<core::Ref, 3> inputs{{{kPid, 0, 514}, {kPid, 0, 512}, {kPid, 0, 513}}};
            REQUIRE(c.groups().stageConfig(core::GroupKind::Command, 0, 0, 1, inputs).ok());
            tick(); REQUIRE(c.groups().complete(core::GroupKind::Command, 0, 0).ok());
        }
        REQUIRE(c.start().ok());
    }
    /// One loop tick, then the plant integrates the duty the pins drive.
    void tick(unsigned n = 1) {
        for (unsigned i = 0; i < n; ++i) {
            c.loop(0).runTick(1);
            const double dt = .001, target = 10.0 * (outputs[0].open ? outputs[0].effective() : 0.F);
            plant_velocity += (target - plant_velocity) * dt / .1;
            plant_position += plant_velocity * dt;
            counters[0].count = static_cast<int32_t>(std::lround(plant_position * 1440.0 / kTwoPi));
        }
    }
    float get(uint8_t type, uint16_t id) const {
        const auto *r = c.findRecord(type, 0); const auto i = r->itemIndex(id);
        REQUIRE(i != core::detail::kNoItem);
        const auto bits = core::loadValue(r->desc->items[i].type, r->bindings[i].ptr);
        switch (r->desc->items[i].type) {
        case defs::ValueType::F32: return defs::f32FromBits(bits);
        case defs::ValueType::I32: return static_cast<float>(static_cast<int32_t>(bits));
        default: return static_cast<float>(bits);
        }
    }
    int32_t count() const {
        const auto *r = c.findRecord(kQuad, 0);
        return static_cast<int32_t>(core::loadValue(defs::ValueType::I32, r->bindings[r->itemIndex(quad::kCount)].ptr));
    }
    void set(uint8_t type, uint16_t id, uint32_t bits) {
        const core::SetEntry entry{{type, 0, id}, bits}; uint32_t applied;
        core::PendingSet pending;
        REQUIRE(c.params().stage({&entry, 1}, {&applied, 1}, pending).ok());
        c.loop(0).runTick(1); REQUIRE(c.params().complete(pending, 0).ok());
    }
    bool send(float duty, float velocity = 0, float position = 0, int64_t at = 0) {
        std::array<uint8_t, 16> bytes{}; drivelink::protocol::wire::Writer w(bytes.data(), bytes.size());
        w.appendU8(drivelink::protocol::core_wire::kVersion); w.appendU8(1); w.appendU16Le(0);
        w.appendU32Le(defs::f32Bits(duty)); w.appendU32Le(defs::f32Bits(velocity)); w.appendU32Le(defs::f32Bits(position));
        return c.groups().receiveCommand(0, {bytes.data(), w.size()}, at ? at : core_os::nowUs() + 1);
    }
    void arm() { REQUIRE(c.arm().ok()); tick(); }
    core::Instance &actuator() { return *c.findRecord(kPwm, 0)->object; }
};

/// Whether `code` is active for `instance`. Sparse slots are stable for the
/// whole test binary and can run out; a code then lives in the safety
/// overflow bits, which only the aggregate query reads (each test starts
/// with no active safety code).
bool active(defs::diag::Code code, uint8_t instance = 0) {
    auto &table = core_os::native::diagTable();
    const auto slot = table.resolve(code.slot, instance);
    if (slot >= diag::detail::kRuntimeSlots) { return core_os::diagDisarmsActive(); }
    return (table.read(slot).state & diag::protocol::kStateActive) != 0;
}

/// The type's own InitFailed records, which the core sends in place of
/// core.InstanceStartFailed: arg0 is the stage, the instance is explicit.
std::vector<core_os::native::RecordedReport> startFailures(defs::diag::Code code) {
    std::vector<core_os::native::RecordedReport> out;
    for (const auto &r : core_os::native::recordedReports()) {
        if (r.code.source == code.source && r.code.code == code.code) { out.push_back(r); }
    }
    return out;
}
} // namespace

TEST_CASE("PWM+DIR output is forced from creation, gated while disarmed and released only by ARM") {
    Hw f; auto &o = outputs[0];
    REQUIRE(fake_motor_hw::output_count == 1);
    CHECK(o.open); CHECK(o.forced); CHECK(o.pwm_pin == 4); CHECK(o.dir_pin == 5);
    REQUIRE(f.send(.3F)); f.tick(3);
    CHECK(o.forced); CHECK(o.duty == 0); CHECK(o.releases == 0);
    CHECK(f.get(kPwm, pwm::kForced) == 1); CHECK(f.get(kPwm, pwm::kAppliedDuty) == 0);
    f.arm();
    CHECK_FALSE(o.forced); CHECK(o.releases == 1); CHECK(f.get(kPwm, pwm::kForced) == 0);
    REQUIRE(f.send(.3F)); f.tick();
    CHECK(o.duty == doctest::Approx(.3F)); CHECK(f.get(kPwm, pwm::kAppliedDuty) == doctest::Approx(.3F));
    f.c.disarm(); f.tick();
    CHECK(o.forced); CHECK(o.duty == 0); CHECK(f.get(kPwm, pwm::kAppliedDuty) == 0); CHECK(f.get(kPwm, pwm::kForced) == 1);
}

TEST_CASE("The actuator caps duty, applies invert and passes a reversal through one zero tick") {
    Hw f; auto &o = outputs[0];
    f.set(kPwm, pwm::kDutyLimit, defs::f32Bits(.2F));
    f.set(kPwm, pwm::kInvert, 1);
    f.arm();
    REQUIRE(f.send(.5F)); f.tick();
    CHECK(f.get(kPwm, pwm::kAppliedDuty) == doctest::Approx(.2F)); CHECK(o.duty == doctest::Approx(-.2F));
    REQUIRE(f.send(-.5F)); f.tick();
    CHECK(f.get(kPwm, pwm::kAppliedDuty) == 0); CHECK(o.duty == 0);
    REQUIRE(f.send(-.5F)); f.tick();
    CHECK(f.get(kPwm, pwm::kAppliedDuty) == doctest::Approx(-.2F)); CHECK(o.duty == doctest::Approx(.2F));
}

TEST_CASE("A request alternating sign every tick writes zero instead of a one-sided bias") {
    Hw f; auto &o = outputs[0];
    f.arm();
    REQUIRE(f.send(.3F)); f.tick(); CHECK(o.duty == doctest::Approx(.3F));
    for (int i = 0; i < 6; ++i) {
        REQUIRE(f.send(i % 2 ? .3F : -.3F)); f.tick();
        CHECK(o.duty == 0);
    }
    REQUIRE(f.send(.3F)); f.tick(); CHECK(o.duty == doctest::Approx(.3F)); // a steady request passes
}

TEST_CASE("The monitor's force stops the output without a loop transition and holds until re-ARM") {
    Hw f; auto &o = outputs[0];
    f.arm(); REQUIRE(f.send(.3F)); f.tick();
    REQUIRE(o.effective() == doctest::Approx(.3F));
    SUBCASE("a direct emergencyStop") {
        { core_os::RealtimeScope rt(true); f.actuator().emergencyStop(); }
        CHECK(o.forced); CHECK(o.effective() == 0);
        // The core is still armed and commands still arrive: the gate holds.
        REQUIRE(f.send(.3F)); f.tick();
        CHECK(o.duty == 0); CHECK(f.get(kPwm, pwm::kForced) == 1);
        f.c.disarm(); f.tick(); f.arm();
        REQUIRE(f.send(.3F)); f.tick();
        CHECK_FALSE(o.forced); CHECK(o.duty == doctest::Approx(.3F));
    }
    SUBCASE("a watchdog trip forces before any loop tick") {
        const auto base = core_os::nowUs(); f.c.monitor(base);
        f.c.loop(0).runTick(1); // the heartbeat advances: no stall, only the watchdog
        { core_os::RealtimeScope rt(true); f.c.monitor(base + 200001); }
        CHECK(f.c.armStatus() == core::ArmStatus::Disarmed);
        CHECK(f.c.lastDisarmReason() == core::DisarmReason::Watchdog);
        CHECK(o.forced); CHECK(o.effective() == 0);
        f.tick(); CHECK(o.duty == 0);
    }
}

TEST_CASE("A stalled control loop leaves the output forced through the monitor alone") {
    Hw f; auto &o = outputs[0];
    f.arm(); REQUIRE(f.send(.3F)); f.tick();
    REQUIRE(o.effective() == doctest::Approx(.3F));
    const auto base = core_os::nowUs(); f.c.monitor(base);
    // No tick runs from here: the heartbeat stops. 3 periods + 5 ms is the
    // limit at 1 kHz, so 9 ms later the monitor must act on its own.
    { core_os::RealtimeScope rt(true); f.c.monitor(base + 7000); }
    CHECK(f.c.armStatus() == core::ArmStatus::Armed);
    CHECK_FALSE(o.forced);
    { core_os::RealtimeScope rt(true); f.c.monitor(base + 9000); }
    CHECK(f.c.armStatus() == core::ArmStatus::Fault);
    CHECK(f.c.lastDisarmReason() == core::DisarmReason::LoopStalled);
    CHECK(o.forced); CHECK(o.effective() == 0);
    CHECK(o.duty == doctest::Approx(.3F)); // the loop never ran: only the force stops it
    // The loop resumes: the disarm transition writes zero; the force holds.
    (void)f.send(.3F); f.tick();
    CHECK(o.forced); CHECK(o.duty == 0); CHECK(f.get(kPwm, pwm::kForced) == 1);
    CHECK(f.get(kPwm, pwm::kAppliedDuty) == 0);
    CHECK(f.c.arm().detail == core::Detail::FaultLatched);
    f.c.monitor(base + 10000);
    REQUIRE(f.c.acknowledgeFault().ok());
    f.arm(); REQUIRE(f.send(.3F)); f.tick();
    CHECK_FALSE(o.forced); CHECK(o.duty == doctest::Approx(.3F));
}

TEST_CASE("A monitor stop racing the ARM release is not undone by it") {
    Hw f; auto &o = outputs[0];
    // The monitor forces after the loop read the stop epoch, and its force
    // lands before the release does: the loop must stop again.
    o.during_release = [](void *a) {
        core_os::RealtimeScope rt(true);
        static_cast<core::Instance *>(a)->emergencyStop();
    };
    o.during_release_ctx = &f.actuator();
    f.arm();
    CHECK(o.releases == 1);
    CHECK(o.forced); CHECK(f.get(kPwm, pwm::kForced) == 1);
    REQUIRE(f.send(.3F)); f.tick();
    CHECK(o.duty == 0); CHECK(o.effective() == 0);
    // A later ARM without the race releases normally.
    f.c.disarm(); f.tick(); f.arm();
    REQUIRE(f.send(.3F)); f.tick();
    CHECK_FALSE(o.forced); CHECK(o.duty == doctest::Approx(.3F));
}

TEST_CASE("Concurrent monitor stops and loop ticks leave no effort after the stop") {
    Hw f; auto &o = outputs[0]; auto &a = f.actuator();
    f.arm();
    std::atomic<bool> go{false};
    std::thread monitor([&] {
        while (!go.load()) {}
        core_os::RealtimeScope rt(true);
        for (int i = 0; i < 2000; ++i) { a.emergencyStop(); }
    });
    go = true;
    for (int i = 0; i < 2000; ++i) { REQUIRE(f.send(.3F)); f.tick(); }
    monitor.join();
    REQUIRE(f.send(.3F)); f.tick();
    CHECK(o.forced); CHECK(o.duty == 0); CHECK(o.effective() == 0);
}

TEST_CASE("Driver errors raise a latched disarming DriverFault and force the output") {
    Hw f; auto &o = outputs[0];
    f.arm(); REQUIRE(f.send(.3F)); f.tick();
    SUBCASE("a failed write") {
        o.fail_write = true; REQUIRE(f.send(.3F)); f.tick();
        CHECK(active(codes::actuator_pwm_dir::kDriverFault)); CHECK(o.forced);
        CHECK(f.c.armStatus() == core::ArmStatus::Fault);
        CHECK(f.c.acknowledgeFault().detail == core::Detail::FaultActive);
        o.fail_write = false; f.tick();
        CHECK_FALSE(active(codes::actuator_pwm_dir::kDriverFault));
        REQUIRE(f.c.acknowledgeFault().ok());
        f.arm(); REQUIRE(f.send(.3F)); f.tick(); CHECK(o.effective() == doctest::Approx(.3F));
    }
    SUBCASE("a failed release on ARM keeps the output forced") {
        f.c.disarm(); f.tick();
        o.fail_release = true; REQUIRE(f.c.arm().ok()); f.tick();
        // Raised by the transition, cleared by the same tick's successful
        // zero write: the latched Fault remains, and ARM can be retried
        // after ACK_FAULT instead of being blocked until a reboot.
        CHECK(f.c.armStatus() == core::ArmStatus::Fault); CHECK(o.forced);
        CHECK(f.get(kPwm, pwm::kForced) == 1);
        CHECK_FALSE(active(codes::actuator_pwm_dir::kDriverFault));
        REQUIRE(f.send(.3F)); f.tick(); CHECK(o.effective() == 0);
        o.fail_release = false; REQUIRE(f.c.acknowledgeFault().ok()); f.arm();
        CHECK_FALSE(o.forced);
    }
    SUBCASE("a single failed monitor force clears once a later force succeeds") {
        o.fail_force = true;
        { core_os::RealtimeScope rt(true); f.actuator().emergencyStop(); }
        o.fail_force = false;
        CHECK(active(codes::actuator_pwm_dir::kDriverFault));
        CHECK(f.c.armStatus() == core::ArmStatus::Fault);
        f.tick(); // the disarm transition forces again, successfully
        f.tick();
        CHECK_FALSE(active(codes::actuator_pwm_dir::kDriverFault));
        REQUIRE(f.c.acknowledgeFault().ok());
        f.arm(); REQUIRE(f.send(.3F)); f.tick(); CHECK(o.effective() == doctest::Approx(.3F));
    }
    SUBCASE("a failed monitor force stays active until a force succeeds") {
        o.fail_force = true;
        { core_os::RealtimeScope rt(true); f.actuator().emergencyStop(); }
        CHECK(active(codes::actuator_pwm_dir::kDriverFault));
        f.tick(); CHECK(active(codes::actuator_pwm_dir::kDriverFault));
        CHECK(o.duty == 0); // the gate holds even though the hardware force failed
        o.fail_force = false;
        { core_os::RealtimeScope rt(true); f.actuator().emergencyStop(); }
        f.tick(); CHECK_FALSE(active(codes::actuator_pwm_dir::kDriverFault)); CHECK(o.forced);
    }
}

TEST_CASE("Start failures report their stage and take no hardware") {
    const auto actuatorInit = codes::actuator_pwm_dir::kInitFailed;
    const auto encoderInit = codes::feedback_quadrature::kInitFailed;
    SUBCASE("an actuator pin left unset") {
        Hw f(Options{.pwm_pin = defs::kNoGpio});
        CHECK(f.c.instancesFailed()); CHECK(fake_motor_hw::output_count == 0);
        const auto failures = startFailures(actuatorInit); REQUIRE(failures.size() == 1);
        CHECK(failures[0].arg0 == 1); CHECK(failures[0].err == -1); CHECK(failures[0].instance == 0);
        CHECK_FALSE(f.c.arm().ok());
    }
    SUBCASE("an actuator driver failure carries its error") {
        Hw f(Options{.pwm_open_error = 0x105});
        CHECK(fake_motor_hw::output_count == 0);
        const auto failures = startFailures(actuatorInit); REQUIRE(failures.size() == 1);
        CHECK(failures[0].arg0 == 2); CHECK(failures[0].err == 0x105);
    }
    SUBCASE("an encoder pin left unset") {
        Hw f(Options{.pin_b = defs::kNoGpio});
        CHECK(fake_motor_hw::counter_count == 0);
        const auto failures = startFailures(encoderInit); REQUIRE(failures.size() == 1);
        CHECK(failures[0].arg0 == 1); CHECK(failures[0].err == -1);
    }
    SUBCASE("an encoder driver failure carries its error") {
        Hw f(Options{.quadrature_open_error = 0x105});
        const auto failures = startFailures(encoderInit); REQUIRE(failures.size() == 1);
        CHECK(failures[0].arg0 == 2); CHECK(failures[0].err == 0x105);
        CHECK_FALSE(f.c.arm().ok());
    }
}

TEST_CASE("The PWM frequency and the glitch filter reach the driver at their defaults and as saved") {
    SUBCASE("defaults") {
        Hw f;
        CHECK(outputs[0].pwm_freq_hz == 25000); CHECK(counters[0].glitch_ns == 1000);
    }
    SUBCASE("saved values") {
        Hw f(Options{.pwm_extra = {{pwm::kPwmFreqHz, 8000}}, .quadrature_extra = {{quad::kGlitchNs, 250}}});
        CHECK(outputs[0].pwm_freq_hz == 8000); CHECK(counters[0].glitch_ns == 250);
        CHECK(f.get(kPwm, pwm::kPwmFreqHz) == 8000); CHECK(f.get(kQuad, quad::kGlitchNs) == 250);
    }
    SUBCASE("a filter turned off") {
        Hw f(Options{.quadrature_extra = {{quad::kGlitchNs, 0}}});
        CHECK(counters[0].glitch_ns == 0);
    }
    SUBCASE("saved values out of range load clamped") {
        Hw f(Options{.pwm_extra = {{pwm::kPwmFreqHz, 1000}}, .quadrature_extra = {{quad::kGlitchNs, 60000}}});
        CHECK(outputs[0].pwm_freq_hz == 5000); CHECK(counters[0].glitch_ns == 10000);
    }
}

TEST_CASE("A staged PWM frequency or glitch filter applies at the next boot, clamped to its range") {
    Hw f;
    auto stage = [&](uint8_t type, uint16_t id, uint32_t bits) {
        const core::SetEntry entry{{type, 0, id}, bits};
        uint32_t applied = 0;
        CHECK(f.c.params().set({&entry, 1}, {&applied, 1}).result == core::Result::PendingReboot);
        return applied;
    };
    CHECK(stage(kPwm, pwm::kPwmFreqHz, 4999) == 5000);
    CHECK(stage(kPwm, pwm::kPwmFreqHz, 100001) == 100000);
    CHECK(stage(kPwm, pwm::kPwmFreqHz, 20000) == 20000);
    CHECK(stage(kQuad, quad::kGlitchNs, 10001) == 10000);
    CHECK(stage(kQuad, quad::kGlitchNs, 0) == 0);
    // The next boot below is a second device beside this one in the fake's
    // one MCU: it needs other units, and they apply at its boot too.
    CHECK(stage(kPwm, pwm::kUnit, 1) == 1);
    CHECK(stage(kQuad, quad::kUnit, 1) == 1);
    f.tick();
    CHECK(f.get(kPwm, pwm::kPwmFreqHz) == 25000); CHECK(f.get(kQuad, quad::kGlitchNs) == 1000);
    CHECK(outputs[0].pwm_freq_hz == 25000); CHECK(counters[0].glitch_ns == 1000);
    CHECK(fake_motor_hw::output_count == 1);
    REQUIRE(f.c.save().ok());

    core::Core next{core::CoreConfig{}};
    REQUIRE(next.init(f.types).ok()); REQUIRE(next.boot(core::prepareBoot(f.store, drivelink::hwcaps::kBoardEsp32s3Devkit)).ok());
    REQUIRE(fake_motor_hw::output_count == 2); REQUIRE(fake_motor_hw::counter_count == 2);
    CHECK(outputs[1].pwm_freq_hz == 20000); CHECK(counters[1].glitch_ns == 0);
    CHECK(outputs[0].unit == 0); CHECK(outputs[1].unit == 1); CHECK(counters[1].unit == 1);
}

TEST_CASE("Two actuators run at their own PWM frequencies") {
    Manual manual;
    core_os::KvStore store;
    std::vector<core::persist::StoredInstance> layout(3);
    const uint8_t type_ids[]{defs::kLoopTypeId, kPwm, kPwm};
    for (size_t i = 0; i < layout.size(); ++i) {
        layout[i].type_id = type_ids[i]; layout[i].instance = i == 2 ? 1 : 0; layout[i].loop = i == 0 ? 255 : 0;
        std::snprintf(layout[i].label, sizeof(layout[i].label), "m%u", static_cast<unsigned>(i));
    }
    layout[0].pairs = {{1, 1000}, {2, 1}};
    layout[1].pairs = {{pwm::kPwmPin, 4}, {pwm::kDirPin, 5}, {pwm::kPwmFreqHz, 5000}, {pwm::kUnit, 0}};
    layout[2].pairs = {{pwm::kPwmPin, 6}, {pwm::kDirPin, 7}, {pwm::kPwmFreqHz, 100000}, {pwm::kUnit, 1}};
    REQUIRE(core::persist::saveConfig(store, 1, layout, {}).ok());
    core::Core c{core::CoreConfig{}};
    const std::array<const core::ModuleType *, 1> types{mod_motor::kHardwareTypes[0]};
    REQUIRE(c.init(types).ok()); REQUIRE(c.boot(core::prepareBoot(store, drivelink::hwcaps::kBoardEsp32s3Devkit)).ok());
    REQUIRE(fake_motor_hw::output_count == 2);
    CHECK(outputs[0].pwm_pin == 4); CHECK(outputs[0].pwm_freq_hz == 5000);
    CHECK(outputs[1].pwm_pin == 6); CHECK(outputs[1].pwm_freq_hz == 100000);
}

TEST_CASE("Every PWM period is shorter than every loop period, as the reversal tick needs") {
    const auto item = [](const defs::TypeDesc &type, uint16_t id) {
        const auto it = std::find_if(type.items.begin(), type.items.end(), [&](const auto &i) { return i.id == id; });
        REQUIRE(it != type.items.end());
        return *it;
    };
    const defs::ItemDesc freq = item(pwm::kDesc, pwm::kPwmFreqHz), rate = item(defs::loop::kDesc, defs::loop::kRateHz);
    REQUIRE(freq.has_min); REQUIRE(rate.has_max);
    CHECK(core::periodUsFromHz(freq.min_bits) < core::periodUsFromHz(rate.max_bits));
}

TEST_CASE("Destroying the core leaves the output forced and released") {
    {
        Hw f; f.arm(); REQUIRE(f.send(.3F)); f.tick();
        REQUIRE(outputs[0].effective() == doctest::Approx(.3F));
    }
    CHECK_FALSE(outputs[0].open); CHECK(outputs[0].forced);
}

TEST_CASE("Quadrature feedback scales, inverts across the int32 range and keeps its count across arm transitions") {
    Hw f(Options{.controller = false});
    REQUIRE(fake_motor_hw::counter_count == 1);
    CHECK(counters[0].pin_a == 6); CHECK(counters[0].pin_b == 7); CHECK(counters[0].pullup);
    f.tick(); // the plant (no controller, zero duty) keeps the count at 0
    counters[0].count = 1440; f.c.loop(0).runTick(1);
    CHECK(f.count() == 1440); CHECK(f.get(kQuad, quad::kPosition) == doctest::Approx(kTwoPi));
    f.set(kQuad, quad::kInvert, 1);
    counters[0].count = 5; f.c.loop(0).runTick(1); CHECK(f.count() == -5);
    counters[0].count = INT32_MIN; f.c.loop(0).runTick(1); CHECK(f.count() == INT32_MIN);
    counters[0].count = INT32_MAX; f.c.loop(0).runTick(1); CHECK(f.count() == -INT32_MAX);
    CHECK(std::isfinite(f.get(kQuad, quad::kVelocity)));
    f.c.disarm(); f.c.loop(0).runTick(1); CHECK(f.count() == -INT32_MAX);
}

TEST_CASE("A counter with measured timing: dt between its samples, stale samples skipped") {
    Hw f(Options{.controller = false, .quadrature_extra = {{quad::kVelocityCutoff, defs::f32Bits(0.F)}},
                 .measured_counter = true});
    REQUIRE(counters[0].measured);
    counters[0].time_us = 1000; counters[0].count = 0; f.c.loop(0).runTick(1); // primes
    CHECK(f.get(kQuad, quad::kVelocity) == 0);
    counters[0].time_us = 3000; counters[0].count = 144; f.c.loop(0).runTick(1);
    const float v = .1F * kTwoPi / .002F; // 0.1 rev in 2 ms, not in the 1 ms tick
    CHECK(f.get(kQuad, quad::kVelocity) == doctest::Approx(v));
    // No new sample: the count and the estimate stay, whatever the count reads.
    counters[0].stale = true; counters[0].count = 999; f.c.loop(0).runTick(3);
    CHECK(f.count() == 144); CHECK(f.get(kQuad, quad::kVelocity) == doctest::Approx(v));
    CHECK(f.get(kQuad, quad::kPosition) == doctest::Approx(.1F * kTwoPi));
    // The next fresh sample spans the gap: its own times, not the ticks'.
    counters[0].stale = false; counters[0].time_us = 7000; counters[0].count = 288; f.c.loop(0).runTick(1);
    CHECK(f.count() == 288);
    CHECK(f.get(kQuad, quad::kVelocity) == doctest::Approx(.1F * kTwoPi / .004F));
}

TEST_CASE("A measured sample not after the previous one becomes the new base, keeping the velocity") {
    Hw f(Options{.controller = false, .quadrature_extra = {{quad::kVelocityCutoff, defs::f32Bits(0.F)}},
                 .measured_counter = true});
    const auto rate = [](float counts, float seconds) { return counts / 1440.F * kTwoPi / seconds; };
    counters[0].time_us = 1000; counters[0].count = 0; f.c.loop(0).runTick(1); // primes
    counters[0].time_us = 3000; counters[0].count = 144; f.c.loop(0).runTick(1);
    const float v = rate(144, .002F);
    REQUIRE(f.get(kQuad, quad::kVelocity) == doctest::Approx(v));
    // Backwards (a reset or reordered time base): the count and position
    // follow, the velocity stays.
    counters[0].time_us = 2000; counters[0].count = 200; f.c.loop(0).runTick(1);
    CHECK(f.count() == 200);
    CHECK(f.get(kQuad, quad::kPosition) == doctest::Approx(200.F / 1440.F * kTwoPi));
    CHECK(f.get(kQuad, quad::kVelocity) == doctest::Approx(v));
    // The next interval is measured from that sample, time and count alike:
    // 100 counts in 2 ms, not 156 counts (from 144) in 1 ms (from 3000).
    counters[0].time_us = 4000; counters[0].count = 300; f.c.loop(0).runTick(1);
    CHECK(f.get(kQuad, quad::kVelocity) == doctest::Approx(rate(100, .002F)));
    // The same time again: a new base as well.
    counters[0].count = 350; f.c.loop(0).runTick(1);
    CHECK(f.count() == 350);
    CHECK(f.get(kQuad, quad::kVelocity) == doctest::Approx(rate(100, .002F)));
    counters[0].time_us = 5000; counters[0].count = 400; f.c.loop(0).runTick(1);
    CHECK(f.get(kQuad, quad::kVelocity) == doctest::Approx(rate(50, .001F)));
}

TEST_CASE("A restarted counter's sample re-primes the estimator: the new base, velocity 0") {
    Hw f(Options{.controller = false, .quadrature_extra = {{quad::kVelocityCutoff, defs::f32Bits(0.F)}},
                 .measured_counter = true});
    const auto rate = [](float counts, float seconds) { return counts / 1440.F * kTwoPi / seconds; };
    counters[0].time_us = 1000; counters[0].count = 0; f.c.loop(0).runTick(1); // primes
    counters[0].time_us = 3000; counters[0].count = 144; f.c.loop(0).runTick(1);
    const float v = rate(144, .002F);
    REQUIRE(f.get(kQuad, quad::kVelocity) == doctest::Approx(v));
    // An aux reset 50 ms later: the backend continues the count; the logic
    // must not read 6 counts over 50 ms as a speed, nor keep the old one.
    counters[0].restart = true; counters[0].time_us = 53000; counters[0].count = 150; f.c.loop(0).runTick(1);
    CHECK(f.count() == 150);
    CHECK(f.get(kQuad, quad::kPosition) == doctest::Approx(150.F / 1440.F * kTwoPi));
    CHECK(f.get(kQuad, quad::kVelocity) == 0.F);
    // The next interval starts at the restart sample.
    counters[0].time_us = 55000; counters[0].count = 222; f.c.loop(0).runTick(1);
    CHECK(f.get(kQuad, quad::kVelocity) == doctest::Approx(rate(72, .002F)));
}

TEST_CASE("The logic polls each backend once per tick, before its write or read") {
    Hw f(Options{.controller = false});
    f.tick(3);
    CHECK(outputs[0].polls == 3);
    CHECK(counters[0].polls == 3);
    CHECK(outputs[0].writes_at_poll + 1 == outputs[0].writes); // the tick's write came after
    CHECK(counters[0].reads_at_poll + 1 == counters[0].reads);
    // A failed read still polled first.
    counters[0].fail_read = true; f.tick();
    CHECK(counters[0].polls == 4);
}

TEST_CASE("A counter with nominal timing: a stale tick keeps the measurement and its dt joins the next interval") {
    Hw f(Options{.controller = false, .quadrature_extra = {{quad::kVelocityCutoff, defs::f32Bits(0.F)}}});
    REQUIRE_FALSE(counters[0].measured);
    const auto rate = [](float counts, float seconds) { return counts / 1440.F * kTwoPi / seconds; };
    counters[0].count = 0; f.c.loop(0).runTick(1); // primes
    counters[0].count = 144; f.c.loop(0).runTick(1);
    const float v = rate(144, .001F);
    REQUIRE(f.get(kQuad, quad::kVelocity) == doctest::Approx(v));
    counters[0].stale = true; counters[0].count = 999;
    f.c.loop(0).runTick(1); f.c.loop(0).runTick(1);
    CHECK(f.count() == 144); CHECK(f.get(kQuad, quad::kVelocity) == doctest::Approx(v));
    counters[0].stale = false; counters[0].count = 288; f.c.loop(0).runTick(1);
    CHECK(f.count() == 288);
    CHECK(f.get(kQuad, quad::kVelocity) == doctest::Approx(rate(144, .003F))); // 1 ms + 2 ms skipped
}

TEST_CASE("A second instantiation of the shared logic uses its own backend factory and diag codes") {
    Hw f(Options{.test_traits = true}); auto &o = outputs[0];
    REQUIRE_FALSE(f.c.instancesFailed());
    CHECK(o.pwm_freq_hz == 12345); // its own factory, not the saved 25 kHz
    CHECK(counters[0].measured);
    CHECK(o.forced); // forced from creation, as the local type
    // The controller wires to it through the same interfaces and closes the loop.
    f.arm(); REQUIRE(f.send(.3F)); f.tick();
    CHECK(o.effective() == doctest::Approx(.3F)); CHECK_FALSE(o.forced);
    SUBCASE("a failed write raises the traits' code, not actuator_pwm_dir's") {
        o.fail_write = true; REQUIRE(f.send(.3F)); f.tick();
        CHECK(active(codes::actuator_servo_pwm::kDriverFault)); CHECK(o.forced);
        CHECK(f.c.armStatus() == core::ArmStatus::Fault);
        o.fail_write = false; f.tick();
        CHECK_FALSE(active(codes::actuator_servo_pwm::kDriverFault));
        REQUIRE(f.c.acknowledgeFault().ok());
    }
    SUBCASE("a failed read raises the traits' code, not feedback_quadrature's") {
        counters[0].fail_read = true; f.c.loop(0).runTick(1);
        CHECK(active(codes::actuator_pwm_dir::kDriverFault));
        CHECK(std::isnan(f.get(kQuad, quad::kPosition)));
        counters[0].fail_read = false; f.c.loop(0).runTick(1);
        CHECK_FALSE(active(codes::actuator_pwm_dir::kDriverFault));
        REQUIRE(f.c.acknowledgeFault().ok());
    }
}

TEST_CASE("A failed encoder read reports NaN, raises ReadFailed and the controller drives zero") {
    Hw f; auto &o = outputs[0];
    f.arm(); REQUIRE(f.send(.3F)); f.tick();
    REQUIRE(o.duty == doctest::Approx(.3F));
    counters[0].fail_read = true; REQUIRE(f.send(.3F)); f.c.loop(0).runTick(1);
    CHECK(std::isnan(f.get(kQuad, quad::kPosition))); CHECK(std::isnan(f.get(kQuad, quad::kVelocity)));
    CHECK(o.duty == 0);
    CHECK(active(codes::feedback_quadrature::kReadFailed));
    CHECK(f.c.armStatus() == core::ArmStatus::Fault);
    counters[0].fail_read = false; f.c.loop(0).runTick(1);
    CHECK_FALSE(active(codes::feedback_quadrature::kReadFailed));
    CHECK(std::isfinite(f.get(kQuad, quad::kPosition)));
    REQUIRE(f.c.acknowledgeFault().ok());
}

TEST_CASE("Real module types close velocity and position loops on a fake plant") {
    Hw f;
    f.set(kPid, 16, 1); // velocity mode, set while disarmed
    f.arm();
    for (int i = 0; i < 3000; ++i) { REQUIRE(f.send(0, 2)); f.tick(); }
    CHECK(f.get(kQuad, quad::kVelocity) == doctest::Approx(2).epsilon(.1));
    CHECK(f.plant_velocity == doctest::Approx(2).epsilon(.1));
    f.c.disarm(); f.tick(); CHECK(outputs[0].forced);
    f.set(kPid, 16, 2); // position mode
    f.arm();
    const float target = f.get(kQuad, quad::kPosition) + 1.F;
    for (int i = 0; i < 4000; ++i) { REQUIRE(f.send(0, 0, target)); f.tick(); }
    CHECK(f.get(kQuad, quad::kPosition) == doctest::Approx(target).epsilon(.02));
}

TEST_CASE("The motor backends take the unit they are given and no other (D-87)") {
    fake_motor_hw::reset();
    core_os::Err err = 0;
    auto first = mod_motor::hw::openPwmDir(2, 4, 5, 20000, err);
    REQUIRE(first); CHECK(err == 0); CHECK(outputs[0].unit == 2);
    CHECK_FALSE(mod_motor::hw::openPwmDir(2, 6, 7, 20000, err)); CHECK(err == fake_motor_hw::kErrBusy);
    CHECK_FALSE(mod_motor::hw::openPwmDir(6, 6, 7, 20000, err)); CHECK(err == fake_motor_hw::kErrInvalidArg);
    auto other = mod_motor::hw::openPwmDir(5, 6, 7, 20000, err);
    CHECK(other);
    first.reset(); // a released unit opens again
    CHECK(mod_motor::hw::openPwmDir(2, 8, 9, 20000, err));

    auto counter = mod_motor::hw::openQuadrature(3, 10, 11, true, 0, err);
    REQUIRE(counter); CHECK(counters[0].unit == 3);
    CHECK_FALSE(mod_motor::hw::openQuadrature(3, 12, 13, true, 0, err)); CHECK(err == fake_motor_hw::kErrBusy);
    CHECK_FALSE(mod_motor::hw::openQuadrature(4, 12, 13, true, 0, err)); CHECK(err == fake_motor_hw::kErrInvalidArg);
}
