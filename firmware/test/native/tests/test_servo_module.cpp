// actuator.servo_pwm against the fake LEDC driver backend (fake_servo_hw.cpp).
// Ticks run through Loop::runTick, so the real-time guard covers every tick,
// every arm transition, every staged OnChange hook, and every driver call.
#include "doctest.h"
#include "fake_servo_hw.hpp"
#include "core/core.hpp"
#include "core/persistence.hpp"
#include "core_os/clock.hpp"
#include "core_os/native_boot.hpp"
#include "core_os/native_diag.hpp"
#include "core_os/native_task.hpp"
#include "core_os/realtime.hpp"
#include "diag_table.hpp"
#include "mod_motor/modules.hpp"
#include "mod_servo/modules.hpp"
#include "mod_servo/shared_logic.hpp"
#include "drivelink/protocol/core_codec.hpp"
#include "drivelink/protocol/gen/type_actuator_servo_pwm.hpp"
#include "drivelink/protocol/gen/type_controller_cascade_pid.hpp"
#include "drivelink/protocol/gen/type_feedback_quadrature.hpp"
#include "drivelink/protocol/gen/type_loop.hpp"
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <limits>
#include <thread>
#include <vector>

namespace {
namespace defs = drivelink::protocol::defs;
namespace codes = defs::diag::codes::actuator_servo_pwm;
namespace srv = defs::actuator_servo_pwm;
namespace lp = defs::loop;
using fake_servo_hw::channels;
using fake_servo_hw::timers;

constexpr uint8_t kServo = srv::kTypeId;
constexpr float kHalfPi = 1.5707964F;

// A second instantiation of the servo logic, as the aux servo will be: the
// same items, another backend factory (a fixed 333 Hz channel) and other
// diag codes.
std::unique_ptr<mod_servo::hw::ServoOutput> openTestServo(core::InstanceContext &ctx, mod_servo::ServoHw &hw, uint16_t)
{
    if (!ctx.bindParam(srv::kPwmPin, &hw.pwm_pin) || !ctx.bindParam(srv::kUnit, &hw.unit) ||
        !ctx.bindParam(srv::kLedcTimer, &hw.ledc_timer)) {
        return nullptr;
    }
    core_os::Err err = 0;
    auto out = mod_servo::hw::openServoPwm(hw.unit, hw.ledc_timer, hw.pwm_pin, 333, err);
    if (!out) {
        ctx.fail(9, err);
    }
    return out;
}
mod_servo::ServoTraits testServoTraits()
{
    mod_servo::ServoTraits t = mod_servo::kServoPwmTraits;
    t.driver_fault = defs::diag::codes::actuator_pwm_dir::kDriverFault;
    t.config_invalid = defs::diag::codes::feedback_quadrature::kReadFailed;
    t.open = openTestServo;
    return t;
}
const mod_servo::ServoTraits kTestServoTraits = testServoTraits();
core::Instance *makeTestServo(const core::InstanceConfig &) { return mod_servo::createServoPwm(kTestServoTraits); }
const core::ModuleType kTestServoType{srv::kDesc, makeTestServo};

struct Manual {
    Manual()
    {
        core_os::native::setManualScheduling(true);
        core_os::native::resetRecordedDiag();
        core_os::native::resetBootInfo();
        fake_servo_hw::reset();
    }
    ~Manual()
    {
        core_os::native::setManualScheduling(false);
        core_os::native::resetRecordedDiag();
    }
};

struct ServoOptions {
    uint8_t pwm_pin = 4;
    uint8_t unit = 0, ledc_timer = 0; ///< the LEDC channel and timer (D-87, D-70)
    uint32_t loop_rate_hz = 100; // 10 ms tick period by default for readable slew math
    bool loop_realtime = true;
    core_os::Err open_error = 0;
    std::vector<core::ParamPair> extra{};
    bool test_traits = false; ///< kTestServoType, the second instantiation
};

/// One loop + one actuator.servo_pwm instance (instance 0), with a command
/// group targeting position_sp.
struct ServoFixture {
    Manual manual;
    core_os::KvStore store;
    core::Core c{core::CoreConfig{}};
    std::array<const core::ModuleType *, 1> types{&mod_servo::kServoPwmType};
    int64_t next_cmd_us = 0;

    explicit ServoFixture(ServoOptions o = {})
    {
        if (o.test_traits) {
            types[0] = &kTestServoType;
        }
        std::vector<core::persist::StoredInstance> layout(2);
        layout[0].type_id = defs::kLoopTypeId;
        layout[0].instance = 0;
        layout[0].loop = core::kNoLoop;
        std::snprintf(layout[0].label, sizeof(layout[0].label), "loop0");
        layout[0].pairs = {{lp::kRateHz, o.loop_rate_hz}, {lp::kRealtime, o.loop_realtime ? 1U : 0U}};

        layout[1].type_id = kServo;
        layout[1].instance = 0;
        layout[1].loop = 0;
        std::snprintf(layout[1].label, sizeof(layout[1].label), "servo0");
        layout[1].pairs = {{srv::kPwmPin, o.pwm_pin}, {srv::kUnit, o.unit}, {srv::kLedcTimer, o.ledc_timer}};
        layout[1].pairs.insert(layout[1].pairs.end(), o.extra.begin(), o.extra.end());

        REQUIRE(core::persist::saveConfig(store, 1, layout, {}).ok());
        fake_servo_hw::fail_next_open = o.open_error;
        REQUIRE(c.init(types).ok());
        REQUIRE(c.boot(core::prepareBoot(store, drivelink::hwcaps::kBoardEsp32s3Devkit)).ok());
        if (!c.instancesFailed()) {
            const core::Ref input{kServo, 0, srv::kPositionSp};
            REQUIRE(c.groups().stageConfig(core::GroupKind::Command, 0, 0, 1, {&input, 1}).ok());
            tick();
            REQUIRE(c.groups().complete(core::GroupKind::Command, 0, 0).ok());
        }
        REQUIRE(c.start().ok());
    }

    void tick(unsigned n = 1)
    {
        for (unsigned i = 0; i < n; ++i) {
            c.loop(0).runTick(1);
        }
    }

    float getFloat(uint16_t id, uint8_t instance = 0) const
    {
        const auto *r = c.findRecord(kServo, instance);
        REQUIRE(r != nullptr);
        const auto i = r->itemIndex(id);
        REQUIRE(i != core::detail::kNoItem);
        const auto bits = core::loadValue(r->desc->items[i].type, r->bindings[i].ptr);
        return r->desc->items[i].type == defs::ValueType::F32 ? defs::f32FromBits(bits) : static_cast<float>(bits);
    }

    bool getBool(uint16_t id, uint8_t instance = 0) const
    {
        const auto *r = c.findRecord(kServo, instance);
        REQUIRE(r != nullptr);
        const auto i = r->itemIndex(id);
        REQUIRE(i != core::detail::kNoItem);
        return core::loadValue(r->desc->items[i].type, r->bindings[i].ptr) != 0U;
    }

    uint32_t getBits(uint16_t id, uint8_t instance = 0) const
    {
        const auto *r = c.findRecord(kServo, instance);
        REQUIRE(r != nullptr);
        const auto i = r->itemIndex(id);
        REQUIRE(i != core::detail::kNoItem);
        return core::loadValue(r->desc->items[i].type, r->bindings[i].ptr);
    }

    core::Status stageSet(uint16_t id, uint32_t bits)
    {
        const core::SetEntry entry{{kServo, 0, id}, bits};
        uint32_t applied = 0;
        core::PendingSet pending;
        const auto st = c.params().stage({&entry, 1}, {&applied, 1}, pending);
        if (!st.ok()) {
            return st;
        }
        tick();
        return c.params().complete(pending, 0);
    }

    void set(uint16_t id, uint32_t bits) { REQUIRE(stageSet(id, bits).ok()); }
    void setFloat(uint16_t id, float value) { set(id, defs::f32Bits(value)); }

    bool send(float position, int64_t at = 0, bool keepalive = false)
    {
        std::array<uint8_t, 8> bytes{};
        drivelink::protocol::wire::Writer w(bytes.data(), bytes.size());
        w.appendU8(drivelink::protocol::core_wire::kVersion);
        w.appendU8(1);
        w.appendU16Le(0);
        if (!keepalive) {
            w.appendU32Le(defs::f32Bits(position));
        }
        int64_t ts = at;
        if (ts == 0) {
            const int64_t now_plus = core_os::nowUs() + 1;
            next_cmd_us = (now_plus > next_cmd_us) ? now_plus : (next_cmd_us + 1);
            ts = next_cmd_us;
        }
        return c.groups().receiveCommand(0, {bytes.data(), w.size()}, ts);
    }

    void arm()
    {
        REQUIRE(c.arm().ok());
        tick();
    }

    core::Instance &servo() { return *c.findRecord(kServo, 0)->object; }

    core::Status runServoAction(uint16_t action_id)
    {
        core::ActionArgs args{};
        core::ActionOut out{};
        core_os::RealtimeScope rt(true);
        return servo().runAction(action_id, args, out);
    }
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

std::vector<core_os::native::RecordedReport> startFailures(defs::diag::Code code)
{
    std::vector<core_os::native::RecordedReport> out;
    for (const auto &r : core_os::native::recordedReports()) {
        if (r.code.source == code.source && r.code.code == code.code) {
            out.push_back(r);
        }
    }
    return out;
}

} // namespace

TEST_CASE("Servo start stages: unset pin, driver error, and no hardware claimed on failure")
{
    SUBCASE("unset pwm_pin reports stage 1 and claims no channel or timer")
    {
        ServoFixture f(ServoOptions{.pwm_pin = defs::kNoGpio});
        CHECK(f.c.instancesFailed() == 1);
        CHECK(fake_servo_hw::open_channel_count == 0);
        CHECK(fake_servo_hw::activeTimerCount() == 0);
        CHECK(fake_servo_hw::total_opens == 0);
        const auto fails = startFailures(codes::kInitFailed);
        REQUIRE(fails.size() == 1);
        CHECK(fails[0].arg0 == 1);
        CHECK(fails[0].err == -1);
        CHECK(fails[0].instance == 0);
        CHECK(f.c.arm().detail == core::Detail::StartFailed);
    }

    SUBCASE("driver open failure reports stage 2 with error code")
    {
        ServoFixture f(ServoOptions{.open_error = fake_servo_hw::kErrNotFound});
        CHECK(f.c.instancesFailed() == 1);
        CHECK(fake_servo_hw::open_channel_count == 0);
        CHECK(fake_servo_hw::activeTimerCount() == 0);
        const auto fails = startFailures(codes::kInitFailed);
        REQUIRE(fails.size() == 1);
        CHECK(fails[0].arg0 == 2);
        CHECK(fails[0].err == fake_servo_hw::kErrNotFound);
        CHECK(f.c.arm().detail == core::Detail::StartFailed);
    }

    SUBCASE("runs in a non-real-time loop as well as a real-time loop")
    {
        ServoFixture f(ServoOptions{.loop_realtime = false});
        CHECK(f.c.instancesFailed() == 0);
        f.arm();
        REQUIRE(f.send(0.0F));
        f.tick();
        CHECK(f.getBool(srv::kOutputActive));
        CHECK(channels[0].effectiveTicks() == 1229U);
    }
}

TEST_CASE("Servo LEDC pool: 8 channels, 4 shared frequency timers, and clean release on destruction")
{
    namespace core_codes = defs::diag::codes::core;
    // The S3's LEDC channels 0..7 and timers 0..3 are named in the layout
    // (D-87, D-70): validation refuses what the pool can't hold.
    const auto servoLayout = [](std::span<const uint8_t> units, std::span<const uint8_t> ledc,
                                std::span<const uint16_t> freqs) {
        std::vector<core::persist::StoredInstance> layout(units.size() + 1U);
        layout[0].type_id = defs::kLoopTypeId;
        layout[0].instance = 0;
        layout[0].loop = core::kNoLoop;
        std::snprintf(layout[0].label, sizeof(layout[0].label), "loop0");
        layout[0].pairs = {{lp::kRateHz, 100}, {lp::kRealtime, 1}};
        for (size_t i = 0; i < units.size(); ++i) {
            auto &e = layout[i + 1];
            e.type_id = kServo;
            e.instance = static_cast<uint8_t>(i);
            e.loop = 0;
            std::snprintf(e.label, sizeof(e.label), "s%u", static_cast<unsigned>(i));
            e.pairs = {{srv::kPwmPin, static_cast<uint32_t>(4U + i)}, {srv::kUnit, units[i]},
                       {srv::kLedcTimer, ledc[i]}, {srv::kPwmFreqHz, freqs[i]}};
        }
        return layout;
    };

    SUBCASE("8 channels share 1 timer; a 9th channel is refused by validation")
    {
        Manual manual;
        core_os::KvStore store;
        const std::array<uint8_t, 9> units{0, 1, 2, 3, 4, 5, 6, 7, 8};
        const std::array<uint8_t, 9> ledc_timers{};
        std::array<uint16_t, 9> freqs{};
        freqs.fill(50);
        REQUIRE(core::persist::saveConfig(store, 1, servoLayout(units, ledc_timers, freqs), {}).ok());

        {
            core::CoreConfig cfg;
            cfg.max_instances = 16;
            core::Core c(cfg);
            const std::array<const core::ModuleType *, 1> types{&mod_servo::kServoPwmType};
            REQUIRE(c.init(types).ok());
            REQUIRE(c.boot(core::prepareBoot(store, drivelink::hwcaps::kBoardEsp32s3Devkit)).ok());
            CHECK(c.layoutInvalid());
            CHECK(c.instancesFailed() == 1);
            CHECK(c.findRecord(kServo, 8)->state == core::InstanceState::Invalid);
            CHECK(fake_servo_hw::open_channel_count == 8);
            CHECK(fake_servo_hw::activeTimerCount() == 1);
            CHECK(timers[0].ref_count == 8);
            CHECK(timers[0].freq_hz == 50);

            const auto invalid = startFailures(core_codes::kLayoutInvalid);
            REQUIRE(invalid.size() == 1);
            CHECK(invalid[0].arg1 == static_cast<uint32_t>(core::Detail::InvalidUnit));
            CHECK(startFailures(codes::kInitFailed).empty());
        }
        // Destructor releases all 8 channels and the shared timer.
        CHECK(fake_servo_hw::open_channel_count == 0);
        CHECK(fake_servo_hw::activeTimerCount() == 0);
        for (size_t i = 0; i < fake_servo_hw::kMaxChannels; ++i) {
            CHECK_FALSE(channels[i].open.load());
            CHECK(channels[i].stopped.load());
        }
    }

    SUBCASE("4 timers at their own frequencies; another frequency on a used timer is refused")
    {
        Manual manual;
        core_os::KvStore store;
        const std::array<uint8_t, 6> units{0, 1, 2, 3, 4, 5};
        const std::array<uint8_t, 6> ledc_timers{0, 1, 2, 3, 0, 0};
        const std::array<uint16_t, 6> freqs{50, 100, 200, 333, 150, 50};
        REQUIRE(core::persist::saveConfig(store, 1, servoLayout(units, ledc_timers, freqs), {}).ok());

        {
            core::Core c(core::CoreConfig{});
            const std::array<const core::ModuleType *, 1> types{&mod_servo::kServoPwmType};
            REQUIRE(c.init(types).ok());
            REQUIRE(c.boot(core::prepareBoot(store, drivelink::hwcaps::kBoardEsp32s3Devkit)).ok());
            CHECK(c.instancesFailed() == 1);
            CHECK(c.findRecord(kServo, 4)->state == core::InstanceState::Invalid); // 150 Hz on the 50 Hz timer
            CHECK(fake_servo_hw::open_channel_count == 5);
            CHECK(fake_servo_hw::activeTimerCount() == 4);
            CHECK(timers[0].freq_hz == 50);
            CHECK(timers[0].ref_count == 2); // instances 0 and 5 share the 50 Hz timer

            const auto invalid = startFailures(core_codes::kLayoutInvalid);
            REQUIRE(invalid.size() == 1);
            CHECK(invalid[0].arg1 == static_cast<uint32_t>(core::Detail::FrequencyConflict));
        }
        CHECK(fake_servo_hw::open_channel_count == 0);
        CHECK(fake_servo_hw::activeTimerCount() == 0);
    }

    SUBCASE("controller.cascade_pid rejects wiring to actuator.servo_pwm cleanly")
    {
        Manual manual;
        core_os::KvStore store;
        namespace quad = defs::feedback_quadrature;
        namespace pid = defs::controller_cascade_pid;
        std::vector<core::persist::StoredInstance> layout(4);
        layout[0].type_id = defs::kLoopTypeId;
        layout[0].instance = 0;
        layout[0].loop = core::kNoLoop;
        std::snprintf(layout[0].label, sizeof(layout[0].label), "loop0");
        layout[0].pairs = {{lp::kRateHz, 1000}, {lp::kRealtime, 1}};

        layout[1].type_id = kServo;
        layout[1].instance = 0;
        layout[1].loop = 0;
        std::snprintf(layout[1].label, sizeof(layout[1].label), "servo0");
        layout[1].pairs = {{srv::kPwmPin, 4}, {srv::kUnit, 0}, {srv::kLedcTimer, 0}};

        layout[2].type_id = quad::kTypeId;
        layout[2].instance = 0;
        layout[2].loop = 0;
        std::snprintf(layout[2].label, sizeof(layout[2].label), "enc0");
        layout[2].pairs = {{quad::kPinA, 6}, {quad::kPinB, 7}, {quad::kUnit, 0}};

        layout[3].type_id = pid::kTypeId;
        layout[3].instance = 0;
        layout[3].loop = 0;
        std::snprintf(layout[3].label, sizeof(layout[3].label), "pid0");
        layout[3].pairs = {
            {pid::kActuator, static_cast<uint32_t>(kServo) << 8U},
            {pid::kFeedback, static_cast<uint32_t>(quad::kTypeId) << 8U},
        };
        REQUIRE(core::persist::saveConfig(store, 1, layout, {}).ok());

        core::Core c(core::CoreConfig{});
        const std::array<const core::ModuleType *, 3> types{
            &mod_servo::kServoPwmType, mod_motor::kTypes[0], mod_motor::kHardwareTypes[1]};
        REQUIRE(c.init(types).ok());
        REQUIRE(c.boot(core::prepareBoot(store, drivelink::hwcaps::kBoardEsp32s3Devkit)).ok());
        CHECK(c.findRecord(kServo, 0)->state == core::InstanceState::Running);
        CHECK(c.findRecord(pid::kTypeId, 0)->state == core::InstanceState::Failed);
        CHECK(c.instancesFailed() == 1);
    }
}

TEST_CASE("Servo calibration math: linear mapping, 14-bit ticks, invert, soft limits, live trim, and non-finite inputs")
{
    SUBCASE("default 50 Hz mapping, soft limits, invert, and live trim clamped inside pulse bounds")
    {
        ServoFixture f;
        auto &ch = channels[0];
        f.arm();

        // Center 0 rad -> 1500 us -> round(1500 * 50 * 16384 / 1e6) = 1229 ticks
        REQUIRE(f.send(0.0F));
        f.tick();
        CHECK(f.getBool(srv::kOutputActive));
        CHECK_FALSE(f.getBool(srv::kWaitingForCommand));
        CHECK(f.getFloat(srv::kTargetPosition) == doctest::Approx(0.0F));
        CHECK(f.getFloat(srv::kAppliedPosition) == doctest::Approx(0.0F));
        CHECK(f.getFloat(srv::kAppliedPulseUs) == doctest::Approx(1500.0F));
        CHECK(ch.effectiveTicks() == 1229U);

        // Min -pi/2 -> 1000 us -> round(1000 * 50 * 16384 / 1e6) = 819 ticks
        REQUIRE(f.send(-kHalfPi));
        f.tick();
        CHECK(f.getFloat(srv::kAppliedPulseUs) == doctest::Approx(1000.0F));
        CHECK(ch.effectiveTicks() == 819U);

        // Max +pi/2 -> 2000 us -> round(2000 * 50 * 16384 / 1e6) = 1638 ticks
        REQUIRE(f.send(kHalfPi));
        f.tick();
        CHECK(f.getFloat(srv::kAppliedPulseUs) == doctest::Approx(2000.0F));
        CHECK(ch.effectiveTicks() == 1638U);

        // Live trim while armed shifts pulse at center, and clamps inside [min_pulse_us, max_pulse_us] at endpoints.
        REQUIRE(f.send(0.0F));
        f.tick();
        f.setFloat(srv::kTrim, 0.25F); // live param while armed
        const float expected_pulse = 1000.0F + ((0.25F + kHalfPi) / (2.0F * kHalfPi)) * 1000.0F;
        CHECK(f.getFloat(srv::kAppliedPulseUs) == doctest::Approx(expected_pulse).epsilon(1e-4));

        // At +pi/2 with +0.25 rad trim, pulse must stay clamped at max_pulse_us (2000 us).
        REQUIRE(f.send(kHalfPi));
        f.tick();
        CHECK(f.getFloat(srv::kAppliedPulseUs) == doctest::Approx(2000.0F));
        CHECK(ch.effectiveTicks() == 1638U);

        // Locked calibration params are refused while armed.
        CHECK(f.stageSet(srv::kInvert, 1).result == core::Result::Armed);
        CHECK(f.stageSet(srv::kMinPulseUs, 800).result == core::Result::Armed);
        CHECK(f.stageSet(srv::kLimitMax, defs::f32Bits(1.0F)).result == core::Result::Armed);
        CHECK(f.stageSet(srv::kDisarmMode, 1).result == core::Result::Armed);

        // Disarm, configure soft limits [-0.5, 0.5] and invert = true, clear trim.
        f.c.disarm();
        f.tick();
        f.setFloat(srv::kTrim, 0.0F);
        f.setFloat(srv::kLimitMin, -0.5F);
        f.setFloat(srv::kLimitMax, 0.5F);
        f.set(srv::kInvert, 1);

        f.arm();
        // Out-of-range +1.5 clamps to limit_max = +0.5; invert maps +0.5 below center.
        REQUIRE(f.send(1.5F));
        f.tick();
        CHECK(f.getFloat(srv::kTargetPosition) == doctest::Approx(0.5F));
        CHECK(f.getFloat(srv::kAppliedPosition) == doctest::Approx(0.5F));
        const float u_pos = (0.5F - (-kHalfPi)) / (2.0F * kHalfPi);
        const float inv_pulse = 1000.0F + (1.0F - u_pos) * 1000.0F;
        CHECK(f.getFloat(srv::kAppliedPulseUs) == doctest::Approx(inv_pulse).epsilon(1e-4));

        // Out-of-range -1.5 clamps to limit_min = -0.5.
        REQUIRE(f.send(-1.5F));
        f.tick();
        CHECK(f.getFloat(srv::kTargetPosition) == doctest::Approx(-0.5F));
        CHECK(f.getFloat(srv::kAppliedPosition) == doctest::Approx(-0.5F));
    }

    SUBCASE("333 Hz with wide 300..2700 us range computes exact 14-bit ticks strictly below 100% duty")
    {
        ServoFixture f(ServoOptions{
            .extra = {
                {srv::kPwmFreqHz, 333},
                {srv::kMinPulseUs, 300},
                {srv::kMaxPulseUs, 2700},
            },
        });
        auto &ch = channels[0];
        CHECK(ch.pwm_freq_hz == 333);
        f.arm();

        // 300 us @ 333 Hz: round(300 * 333 * 16384 / 1e6) = round(1636.7616) = 1637
        REQUIRE(f.send(-kHalfPi));
        f.tick();
        CHECK(f.getFloat(srv::kAppliedPulseUs) == doctest::Approx(300.0F));
        CHECK(ch.effectiveTicks() == 1637U);

        // 2700 us @ 333 Hz: round(2700 * 333 * 16384 / 1e6) = round(14730.8544) = 14731 (< 16383)
        REQUIRE(f.send(kHalfPi));
        f.tick();
        CHECK(f.getFloat(srv::kAppliedPulseUs) == doctest::Approx(2700.0F));
        CHECK(ch.effectiveTicks() == 14731U);
        CHECK(ch.effectiveTicks() < mod_servo::hw::kMaxDutyTicks);
    }

    SUBCASE("non-finite position_sp is ignored without disturbing current output")
    {
        ServoFixture f;
        auto &ch = channels[0];
        f.arm();

        // Inject NaN directly into bound input while waiting: stays waiting and unpowered.
        const auto *rec = f.c.findRecord(kServo, 0);
        const auto sp_idx = rec->itemIndex(srv::kPositionSp);
        *static_cast<float *>(rec->bindings[sp_idx].ptr) = std::numeric_limits<float>::quiet_NaN();
        *rec->bindings[sp_idx].receipt_us = core_os::nowUs() + 10;
        f.tick();
        CHECK(f.getBool(srv::kWaitingForCommand));
        CHECK_FALSE(f.getBool(srv::kOutputActive));
        CHECK(ch.stopped.load());

        // Drive valid target 0.4 rad.
        REQUIRE(f.send(0.4F, core_os::nowUs() + 20));
        f.tick();
        CHECK(f.getBool(srv::kOutputActive));
        const uint32_t saved_ticks = ch.effectiveTicks();

        // Inject +Inf directly: output remains undisturbed at 0.4 rad.
        *static_cast<float *>(rec->bindings[sp_idx].ptr) = std::numeric_limits<float>::infinity();
        *rec->bindings[sp_idx].receipt_us = core_os::nowUs() + 30;
        f.tick();
        CHECK(f.getBool(srv::kOutputActive));
        CHECK(f.getFloat(srv::kAppliedPosition) == doctest::Approx(0.4F));
        CHECK(ch.effectiveTicks() == saved_ticks);
    }
}

TEST_CASE("Servo ConfigInvalid interlock blocks ARM, forces low even in hold_park, and clears when fixed")
{
    ServoFixture f(ServoOptions{
        .extra = {
            {srv::kDisarmMode, 1}, // hold_park
            {srv::kParkPosition, defs::f32Bits(0.25F)},
        },
    });
    auto &ch = channels[0];
    REQUIRE_FALSE(active(codes::kConfigInvalid));
    CHECK(f.getBool(srv::kOutputActive));
    CHECK_FALSE(ch.stopped.load());

    SUBCASE("min_pulse_us >= max_pulse_us")
    {
        f.set(srv::kMinPulseUs, 2000); // equal
        CHECK(active(codes::kConfigInvalid));
        CHECK(ch.stopped.load());
        CHECK_FALSE(f.getBool(srv::kOutputActive));
        CHECK(f.c.arm().detail == core::Detail::BlocksArm);

        f.set(srv::kMinPulseUs, 2200); // greater
        CHECK(active(codes::kConfigInvalid));
        CHECK(ch.stopped.load());

        f.set(srv::kMinPulseUs, 1000); // restored
        CHECK_FALSE(active(codes::kConfigInvalid));
        CHECK_FALSE(ch.stopped.load());
        CHECK(f.getBool(srv::kOutputActive));
        REQUIRE(f.c.arm().ok());
    }

    SUBCASE("min_angle >= max_angle")
    {
        f.setFloat(srv::kMinAngle, 1.5707964F);
        CHECK(active(codes::kConfigInvalid));
        CHECK(ch.stopped.load());
        CHECK(f.c.arm().detail == core::Detail::BlocksArm);

        f.setFloat(srv::kMinAngle, -1.5707964F);
        CHECK_FALSE(active(codes::kConfigInvalid));
        CHECK(f.getBool(srv::kOutputActive));
    }

    SUBCASE("limit_min > limit_max")
    {
        f.setFloat(srv::kLimitMin, 0.8F);
        f.setFloat(srv::kLimitMax, 0.2F);
        CHECK(active(codes::kConfigInvalid));
        CHECK(ch.stopped.load());
        CHECK(f.c.arm().detail == core::Detail::BlocksArm);

        f.setFloat(srv::kLimitMin, -0.5F);
        CHECK_FALSE(active(codes::kConfigInvalid));
        CHECK(f.getBool(srv::kOutputActive));
    }

    SUBCASE("soft limits outside calibrated angle span")
    {
        f.setFloat(srv::kLimitMin, -2.0F);
        CHECK(active(codes::kConfigInvalid));
        CHECK(ch.stopped.load());
        f.setFloat(srv::kLimitMin, -1.5707964F);
        CHECK_FALSE(active(codes::kConfigInvalid));

        f.setFloat(srv::kLimitMax, 2.0F);
        CHECK(active(codes::kConfigInvalid));
        CHECK(ch.stopped.load());
        f.setFloat(srv::kLimitMax, 1.5707964F);
        CHECK_FALSE(active(codes::kConfigInvalid));
    }

    SUBCASE("max_pulse_us >= period_us and non-finite park_position")
    {
        const auto *rec = f.c.findRecord(kServo, 0);
        const auto max_p_idx = rec->itemIndex(srv::kMaxPulseUs);
        const auto freq_idx = rec->itemIndex(srv::kPwmFreqHz);
        const auto park_idx = rec->itemIndex(srv::kParkPosition);

        // Simulate max_pulse_us * pwm_freq_hz >= 1_000_000 (e.g., 3000 us at 334 Hz).
        *static_cast<uint16_t *>(rec->bindings[freq_idx].ptr) = 334;
        *static_cast<uint16_t *>(rec->bindings[max_p_idx].ptr) = 3000;
        rec->bindings[max_p_idx].hook(rec->object.get(), srv::kMaxPulseUs);
        CHECK(active(codes::kConfigInvalid));
        CHECK(ch.stopped.load());

        // Restore valid pulse/freq.
        *static_cast<uint16_t *>(rec->bindings[freq_idx].ptr) = 50;
        *static_cast<uint16_t *>(rec->bindings[max_p_idx].ptr) = 2000;
        rec->bindings[max_p_idx].hook(rec->object.get(), srv::kMaxPulseUs);
        CHECK_FALSE(active(codes::kConfigInvalid));

        // Non-finite park_position raises ConfigInvalid.
        *static_cast<float *>(rec->bindings[park_idx].ptr) = std::numeric_limits<float>::quiet_NaN();
        rec->bindings[park_idx].hook(rec->object.get(), srv::kParkPosition);
        CHECK(active(codes::kConfigInvalid));
        CHECK(ch.stopped.load());

        *static_cast<float *>(rec->bindings[park_idx].ptr) = 0.0F;
        rec->bindings[park_idx].hook(rec->object.get(), srv::kParkPosition);
        CHECK_FALSE(active(codes::kConfigInvalid));
    }

    SUBCASE("booting with invalid config in hold_park starts forced low and blocks ARM")
    {
        ServoFixture invalid_boot(ServoOptions{
            .extra = {
                {srv::kDisarmMode, 1},
                {srv::kMinPulseUs, 2200},
                {srv::kMaxPulseUs, 2000},
            },
        });
        // Instance index 0 on the second fixture uses channel 1 since `f` holds channel 0.
        CHECK(active(codes::kConfigInvalid));
        CHECK_FALSE(invalid_boot.getBool(srv::kOutputActive));
        CHECK(channels[1].stopped.load());
        CHECK(invalid_boot.c.arm().detail == core::Detail::BlocksArm);
    }
}

TEST_CASE("Servo safety state machine: stop_pwm, hold_park, waiting_for_command, watchdog, stall, and testgen")
{
    SUBCASE("stop_pwm default stays forced low across boot, pre-ARM commands, ARM wait, keepalive, and watchdog")
    {
        ServoFixture f;
        auto &ch = channels[0];

        // Disarmed: output forced low, applied_position 0, applied_pulse_us 0.
        CHECK(ch.stopped.load());
        CHECK_FALSE(f.getBool(srv::kOutputActive));
        CHECK_FALSE(f.getBool(srv::kWaitingForCommand));
        CHECK(f.getFloat(srv::kTargetPosition) == 0.0F);
        CHECK(f.getFloat(srv::kAppliedPosition) == 0.0F);
        CHECK(f.getFloat(srv::kAppliedPulseUs) == 0.0F);

        // Pre-ARM command must never energize on ARM.
        REQUIRE(f.send(0.8F));
        f.tick(2);
        CHECK(ch.stopped.load());

        f.arm();
        CHECK(ch.stopped.load());
        CHECK_FALSE(f.getBool(srv::kOutputActive));
        CHECK(f.getBool(srv::kWaitingForCommand));
        CHECK(f.getFloat(srv::kTargetPosition) == 0.0F);
        CHECK(f.getFloat(srv::kAppliedPosition) == 0.0F);

        // Keepalive does not clear waiting_for_command.
        REQUIRE(f.send(0.0F, 0, true));
        f.tick();
        CHECK(f.getBool(srv::kWaitingForCommand));
        CHECK(ch.stopped.load());

        // Fresh post-ARM command energizes output.
        REQUIRE(f.send(0.5F));
        f.tick();
        CHECK_FALSE(ch.stopped.load());
        CHECK(f.getBool(srv::kOutputActive));
        CHECK_FALSE(f.getBool(srv::kWaitingForCommand));
        CHECK(f.getFloat(srv::kAppliedPosition) == doctest::Approx(0.5F));

        // Watchdog timeout forces PWM low via monitor before any loop tick.
        const auto base = core_os::nowUs();
        f.c.monitor(base);
        f.tick(); // advances heartbeat so only watchdog trips
        {
            core_os::RealtimeScope rt(true);
            f.c.monitor(base + 250000);
        }
        CHECK(f.c.armStatus() == core::ArmStatus::Disarmed);
        CHECK(f.c.lastDisarmReason() == core::DisarmReason::Watchdog);
        CHECK(ch.stopped.load());
        f.tick();
        CHECK_FALSE(f.getBool(srv::kOutputActive));
        CHECK(f.getFloat(srv::kAppliedPosition) == 0.0F);
        CHECK(f.getFloat(srv::kAppliedPulseUs) == 0.0F);
    }

    SUBCASE("hold_park drives clamped park_position while disarmed, on watchdog, on stall, and stops on destruction")
    {
        uint32_t expected_park_ticks = 0;
        {
            ServoFixture f(ServoOptions{
                .extra = {
                    {srv::kDisarmMode, 1},
                    {srv::kLimitMin, defs::f32Bits(-0.5F)},
                    {srv::kLimitMax, defs::f32Bits(0.5F)},
                    {srv::kParkPosition, defs::f32Bits(1.2F)}, // clamped to limit_max = 0.5
                },
            });
            auto &ch = channels[0];
            CHECK_FALSE(ch.stopped.load());
            CHECK(f.getBool(srv::kOutputActive));
            CHECK_FALSE(f.getBool(srv::kWaitingForCommand));
            CHECK(f.getFloat(srv::kTargetPosition) == doctest::Approx(0.5F));
            CHECK(f.getFloat(srv::kAppliedPosition) == doctest::Approx(0.5F));
            expected_park_ticks = ch.effectiveTicks();
            REQUIRE(expected_park_ticks > 1229U); // > center 1500 us

            // ARM retains park pulse with waiting_for_command = true.
            f.arm();
            CHECK_FALSE(ch.stopped.load());
            CHECK(f.getBool(srv::kOutputActive));
            CHECK(f.getBool(srv::kWaitingForCommand));
            CHECK(f.getFloat(srv::kTargetPosition) == doctest::Approx(0.5F));
            CHECK(ch.effectiveTicks() == expected_park_ticks);

            // Command moves servo to -0.5 rad.
            REQUIRE(f.send(-0.5F));
            f.tick();
            CHECK_FALSE(f.getBool(srv::kWaitingForCommand));
            CHECK(f.getFloat(srv::kAppliedPosition) == doctest::Approx(-0.5F));
            CHECK(ch.effectiveTicks() < 1229U);

            // Watchdog timeout immediately moves to park_ticks in monitor before loop runs!
            const auto base = core_os::nowUs();
            f.c.monitor(base);
            f.tick();
            {
                core_os::RealtimeScope rt(true);
                f.c.monitor(base + 250000);
            }
            CHECK(f.c.armStatus() == core::ArmStatus::Disarmed);
            CHECK(f.c.lastDisarmReason() == core::DisarmReason::Watchdog);
            CHECK_FALSE(ch.stopped.load());
            CHECK(ch.effectiveTicks() == expected_park_ticks);

            // Re-arm, move to -0.5, then simulate loop stall -> monitor parks output.
            f.tick();
            f.arm();
            REQUIRE(f.send(-0.5F));
            f.tick();
            CHECK(ch.effectiveTicks() < 1229U);

            const auto stall_base = core_os::nowUs();
            f.c.monitor(stall_base);
            // 100 Hz loop -> period 10 ms -> 3*10 + 5 = 35 ms stall limit; advance 40 ms without ticking.
            {
                core_os::RealtimeScope rt(true);
                f.c.monitor(stall_base + 40000);
            }
            CHECK(f.c.armStatus() == core::ArmStatus::Fault);
            CHECK(f.c.lastDisarmReason() == core::DisarmReason::LoopStalled);
            CHECK_FALSE(ch.stopped.load());
            CHECK(ch.effectiveTicks() == expected_park_ticks);
        }
        // Destruction forces PWM low even in hold_park!
        CHECK_FALSE(channels[0].open.load());
        CHECK(channels[0].stopped.load());
    }

    SUBCASE("testgen drives position_sp and hands off cleanly")
    {
        ServoFixture f;
        f.arm();
        CHECK(f.getBool(srv::kWaitingForCommand));

        core::TestgenConfig cfg{};
        cfg.loop = 0;
        cfg.target = {kServo, 0, srv::kPositionSp};
        cfg.waveform = core::TestgenWaveform::Step;
        cfg.amplitude = 0.6F;
        cfg.duration_ms = 500;
        cfg.repeat = 0;
        uint32_t run = 0;
        REQUIRE(f.c.testgen().stageStart(cfg, run).ok());
        f.tick();
        REQUIRE(f.c.testgen().complete(0, 0).ok());

        CHECK_FALSE(f.getBool(srv::kWaitingForCommand));
        CHECK(f.getBool(srv::kOutputActive));
        CHECK(f.getFloat(srv::kAppliedPosition) == doctest::Approx(0.6F));

        // Stop testgen: servo keeps holding last target until a fresh command arrives.
        REQUIRE(f.c.testgen().stageStop(0).ok());
        f.tick();
        REQUIRE(f.c.testgen().complete(0, 0).ok());
        CHECK(f.getFloat(srv::kAppliedPosition) == doctest::Approx(0.6F));

        REQUIRE(f.send(-0.3F));
        f.tick();
        CHECK(f.getFloat(srv::kAppliedPosition) == doctest::Approx(-0.3F));
    }
}

TEST_CASE("Servo slew-rate limiting: immediate pass-through, snap from stop_pwm, and smooth slew from hold_park")
{
    SUBCASE("stop_pwm snaps on first command from unpowered, then ramps on subsequent targets")
    {
        ServoFixture f(ServoOptions{
            .loop_rate_hz = 100, // dt_s = 0.01 s
            .extra = {{srv::kMaxSpeed, defs::f32Bits(5.0F)}}, // 0.05 rad/tick
        });
        f.arm();

        // First command from unpowered snaps immediately to 0.0 rad (no slew from unknown position).
        REQUIRE(f.send(0.0F));
        f.tick();
        CHECK(f.getFloat(srv::kAppliedPosition) == doctest::Approx(0.0F));

        // Step to +0.20 rad: should take 4 ticks at 0.05 rad/tick.
        REQUIRE(f.send(0.20F));
        f.tick();
        CHECK(f.getFloat(srv::kTargetPosition) == doctest::Approx(0.20F));
        CHECK(f.getFloat(srv::kAppliedPosition) == doctest::Approx(0.05F));
        f.tick();
        CHECK(f.getFloat(srv::kAppliedPosition) == doctest::Approx(0.10F));
        f.tick();
        CHECK(f.getFloat(srv::kAppliedPosition) == doctest::Approx(0.15F));
        f.tick();
        CHECK(f.getFloat(srv::kAppliedPosition) == doctest::Approx(0.20F));
        f.tick();
        CHECK(f.getFloat(srv::kAppliedPosition) == doctest::Approx(0.20F)); // no overshoot

        // Reverse down to -0.10 rad (delta -0.30 rad -> 6 ticks).
        REQUIRE(f.send(-0.10F));
        f.tick();
        CHECK(f.getFloat(srv::kAppliedPosition) == doctest::Approx(0.15F));
        f.tick(5);
        CHECK(f.getFloat(srv::kAppliedPosition) == doctest::Approx(-0.10F));

        // Setting max_speed = 0 live switches to immediate pass-through.
        f.setFloat(srv::kMaxSpeed, 0.0F);
        REQUIRE(f.send(1.0F));
        f.tick();
        CHECK(f.getFloat(srv::kAppliedPosition) == doctest::Approx(1.0F));
    }

    SUBCASE("hold_park slews smoothly from park_position on the very first command")
    {
        ServoFixture f(ServoOptions{
            .loop_rate_hz = 100, // dt_s = 0.01 s
            .extra = {
                {srv::kDisarmMode, 1},
                {srv::kParkPosition, defs::f32Bits(0.0F)},
                {srv::kMaxSpeed, defs::f32Bits(10.0F)}, // 0.10 rad/tick
            },
        });
        f.arm();
        CHECK(f.getBool(srv::kOutputActive));
        CHECK(f.getFloat(srv::kAppliedPosition) == doctest::Approx(0.0F));

        // First post-ARM command slews smoothly out of park_position (no snap).
        REQUIRE(f.send(0.30F));
        f.tick();
        CHECK(f.getFloat(srv::kAppliedPosition) == doctest::Approx(0.10F));
        f.tick();
        CHECK(f.getFloat(srv::kAppliedPosition) == doctest::Approx(0.20F));
        f.tick();
        CHECK(f.getFloat(srv::kAppliedPosition) == doctest::Approx(0.30F));
    }
}

TEST_CASE("Servo actions: release and park armed/disarmed behavior, boundary freshness, and fault handling")
{
    ServoFixture f(ServoOptions{
        .loop_rate_hz = 100,
        .extra = {
            {srv::kParkPosition, defs::f32Bits(0.4F)},
            {srv::kMaxSpeed, defs::f32Bits(10.0F)}, // 0.10 rad/tick
        },
    });
    auto &ch = channels[0];

    // Unknown action rejected.
    const auto bad = f.runServoAction(0x0399);
    CHECK(bad.result == core::Result::InvalidArgument);
    CHECK(bad.detail == core::Detail::UnknownRef);

    // Both release and park refused while disarmed.
    CHECK(f.runServoAction(srv::kRelease).result == core::Result::NotArmed);
    CHECK(f.runServoAction(srv::kPark).result == core::Result::NotArmed);

    // Arm: waiting_for_command = true, unpowered. Run `park` -> snaps to park_position (0.4).
    f.arm();
    REQUIRE(f.runServoAction(srv::kPark).ok());
    f.tick();
    CHECK(f.getBool(srv::kOutputActive));
    CHECK_FALSE(f.getBool(srv::kWaitingForCommand));
    CHECK(f.getFloat(srv::kTargetPosition) == doctest::Approx(0.4F));
    CHECK(f.getFloat(srv::kAppliedPosition) == doctest::Approx(0.4F));

    // Move to 0.7 rad (takes 3 ticks at 0.1 rad/tick).
    REQUIRE(f.send(0.7F));
    f.tick(3);
    CHECK(f.getFloat(srv::kAppliedPosition) == doctest::Approx(0.7F));

    // Run `park` while energized: slews smoothly from 0.7 down to 0.4; stale 0.7 command does not override.
    REQUIRE(f.runServoAction(srv::kPark).ok());
    f.tick();
    CHECK(f.getFloat(srv::kTargetPosition) == doctest::Approx(0.4F));
    CHECK(f.getFloat(srv::kAppliedPosition) == doctest::Approx(0.6F));
    f.tick(2);
    CHECK(f.getFloat(srv::kAppliedPosition) == doctest::Approx(0.4F));

    // Run `release`: cuts PWM immediately and re-enters waiting_for_command.
    REQUIRE(f.runServoAction(srv::kRelease).ok());
    CHECK(ch.stopped.load());
    CHECK_FALSE(f.getBool(srv::kOutputActive));
    CHECK(f.getBool(srv::kWaitingForCommand));
    CHECK(f.getFloat(srv::kTargetPosition) == 0.0F);
    CHECK(f.getFloat(srv::kAppliedPosition) == 0.0F);
    CHECK(f.getFloat(srv::kAppliedPulseUs) == 0.0F);

    // Stale tick does not re-energize.
    f.tick(2);
    CHECK(ch.stopped.load());
    CHECK(f.getBool(srv::kWaitingForCommand));

    // Fresh position_sp after release snaps immediately (unpowered -> energized).
    REQUIRE(f.send(-0.5F));
    f.tick();
    CHECK_FALSE(ch.stopped.load());
    CHECK(f.getBool(srv::kOutputActive));
    CHECK_FALSE(f.getBool(srv::kWaitingForCommand));
    CHECK(f.getFloat(srv::kAppliedPosition) == doctest::Approx(-0.5F));

    // Driver stop failure during release raises DriverFault and returns Fault.
    ch.fail_stop = true;
    CHECK(f.runServoAction(srv::kRelease).result == core::Result::Fault);
    CHECK(active(codes::kDriverFault));
    CHECK(f.c.armStatus() == core::ArmStatus::Fault);
    ch.fail_stop = false;
    f.tick();
    CHECK_FALSE(active(codes::kDriverFault));
    REQUIRE(f.c.acknowledgeFault().ok());
}

TEST_CASE("Servo concurrency and DriverFault: mid-write emergencyStop race, stress test, and fault recovery")
{
    SUBCASE("mid-write emergencyStop race in stop_pwm: stop-epoch catches stale write and forces low")
    {
        ServoFixture f;
        auto &ch = channels[0];
        f.arm();

        // Inject emergencyStop() right before writeDuty() lands its ticks!
        ch.during_write = [](void *inst) {
            core_os::RealtimeScope rt(true);
            static_cast<core::Instance *>(inst)->emergencyStop();
        };
        ch.during_write_ctx = &f.servo();

        REQUIRE(f.send(0.8F));
        f.tick();
        CHECK(ch.stopped.load());
        CHECK(ch.effectiveTicks() == 0U);
        CHECK_FALSE(f.getBool(srv::kOutputActive));

        // Subsequent commands while gate is closed stay stopped until re-ARM.
        REQUIRE(f.send(0.8F));
        f.tick();
        CHECK(ch.stopped.load());

        f.c.disarm();
        f.tick();
        f.arm();
        REQUIRE(f.send(0.8F));
        f.tick();
        CHECK_FALSE(ch.stopped.load());
        CHECK(f.getBool(srv::kOutputActive));
    }

    SUBCASE("mid-write emergencyStop race in hold_park: monitor park wins over stale active write")
    {
        ServoFixture f(ServoOptions{
            .extra = {
                {srv::kDisarmMode, 1},
                {srv::kParkPosition, defs::f32Bits(0.0F)},
            },
        });
        auto &ch = channels[0];
        const uint32_t park_ticks = ch.effectiveTicks();
        REQUIRE(park_ticks == 1229U);

        f.arm();
        ch.during_write = [](void *inst) {
            core_os::RealtimeScope rt(true);
            static_cast<core::Instance *>(inst)->emergencyStop();
        };
        ch.during_write_ctx = &f.servo();

        REQUIRE(f.send(1.0F));
        f.tick();
        CHECK_FALSE(ch.stopped.load());
        CHECK(ch.effectiveTicks() == park_ticks);
        CHECK(f.getFloat(srv::kAppliedPosition) == doctest::Approx(0.0F));
    }

    SUBCASE("concurrent monitor thread hammering emergencyStop leaves output safely stopped")
    {
        ServoFixture f;
        auto &ch = channels[0];
        auto &s = f.servo();
        f.arm();

        std::atomic<bool> go{false};
        std::thread monitor([&] {
            while (!go.load()) {}
            core_os::RealtimeScope rt(true);
            for (int i = 0; i < 2000; ++i) {
                s.emergencyStop();
            }
        });
        go.store(true);
        for (int i = 0; i < 2000; ++i) {
            REQUIRE(f.send(0.7F));
            f.tick();
        }
        monitor.join();

        REQUIRE(f.send(0.7F));
        f.tick();
        CHECK(ch.stopped.load());
        CHECK(ch.effectiveTicks() == 0U);
        CHECK_FALSE(f.getBool(srv::kOutputActive));
    }

    SUBCASE("DriverFault forces low even in hold_park, latches Fault, and recovers cleanly")
    {
        ServoFixture f(ServoOptions{
            .extra = {
                {srv::kDisarmMode, 1},
                {srv::kParkPosition, defs::f32Bits(0.0F)},
            },
        });
        auto &ch = channels[0];
        f.arm();
        REQUIRE(f.send(0.5F));
        f.tick();
        CHECK_FALSE(ch.stopped.load());

        // Write failure forces low even though disarm_mode == hold_park!
        ch.fail_write = true;
        REQUIRE(f.send(0.6F));
        f.tick();
        CHECK(active(codes::kDriverFault));
        CHECK(ch.stopped.load());
        CHECK_FALSE(f.getBool(srv::kOutputActive));
        CHECK(f.c.armStatus() == core::ArmStatus::Fault);
        CHECK(f.c.acknowledgeFault().detail == core::Detail::FaultActive);

        // Recovery clears DriverFault so ACK_FAULT and re-ARM succeed.
        ch.fail_write = false;
        f.tick();
        CHECK_FALSE(active(codes::kDriverFault));
        REQUIRE(f.c.acknowledgeFault().ok());
        f.tick(); // disarmed hold_park resumes once fault cleared
        CHECK_FALSE(ch.stopped.load());
        CHECK(f.getBool(srv::kOutputActive));

        f.arm();
        REQUIRE(f.send(0.3F));
        f.tick();
        CHECK(f.getFloat(srv::kAppliedPosition) == doctest::Approx(0.3F));
    }

    SUBCASE("failed emergencyStop in hold_park falls back to stop() and raises DriverFault")
    {
        ServoFixture f(ServoOptions{
            .extra = {
                {srv::kDisarmMode, 1},
                {srv::kParkPosition, defs::f32Bits(0.0F)},
            },
        });
        auto &ch = channels[0];
        f.arm();
        REQUIRE(f.send(0.5F));
        f.tick();
        CHECK_FALSE(ch.stopped.load());

        ch.fail_write = true;
        {
            core_os::RealtimeScope rt(true);
            f.servo().emergencyStop();
        }
        // writeDuty(park_ticks) failed -> immediately fell back to stop() and raised DriverFault.
        CHECK(ch.stopped.load());
        CHECK(active(codes::kDriverFault));
        CHECK(f.c.armStatus() == core::ArmStatus::Fault);

        ch.fail_write = false;
        f.tick();
        CHECK_FALSE(active(codes::kDriverFault));
        REQUIRE(f.c.acknowledgeFault().ok());
    }

    SUBCASE("failed stop() keeps DriverFault active until stop() succeeds")
    {
        ServoFixture f;
        auto &ch = channels[0];
        f.arm();
        REQUIRE(f.send(0.4F));
        f.tick();

        ch.fail_stop = true;
        {
            core_os::RealtimeScope rt(true);
            f.servo().emergencyStop();
        }
        CHECK(active(codes::kDriverFault));
        f.tick();
        CHECK(active(codes::kDriverFault));

        ch.fail_stop = false;
        f.tick();
        CHECK_FALSE(active(codes::kDriverFault));
        REQUIRE(f.c.acknowledgeFault().ok());
    }
}

TEST_CASE("Servo fallback: the park pulse while hold_park holds, 0 otherwise, passed on only when it changes")
{
    SUBCASE("stop_pwm never has a fallback")
    {
        ServoFixture f;
        f.tick(5);
        f.arm();
        REQUIRE(f.send(0.3F));
        f.tick(3);
        CHECK(channels[0].fallbacks.load() == 0U);
        CHECK(channels[0].fallback_ticks.load() == 0U);
    }

    SUBCASE("hold_park: park, trim, an invalid config, a fault and a disarm_mode change")
    {
        ServoFixture f(ServoOptions{
            .extra = {
                {srv::kDisarmMode, 1},
                {srv::kParkPosition, defs::f32Bits(0.25F)},
            },
        });
        auto &ch = channels[0];
        const uint32_t park = ch.duty_ticks.load(); // disarmed in hold_park: the park pulse
        REQUIRE(park > 0U);
        CHECK(ch.fallback_ticks.load() == park);
        CHECK(ch.fallbacks.load() == 1U); // from start(); unchanged ticks don't repeat it
        f.tick(5);
        CHECK(ch.fallbacks.load() == 1U);

        // It follows park_position (locked while armed, so set disarmed).
        f.setFloat(srv::kParkPosition, 0.75F);
        CHECK(ch.fallback_ticks.load() != park);
        CHECK(ch.fallback_ticks.load() == ch.duty_ticks.load()); // the new park pulse
        CHECK(ch.fallbacks.load() == 2U);
        f.setFloat(srv::kParkPosition, 0.25F);
        CHECK(ch.fallback_ticks.load() == park);
        CHECK(ch.fallbacks.load() == 3U);

        // It follows trim while armed, and stays the park pulse while moving.
        f.arm();
        REQUIRE(f.send(-0.5F));
        f.tick();
        CHECK(ch.fallback_ticks.load() == park);
        f.setFloat(srv::kTrim, 0.1F);
        CHECK(ch.fallback_ticks.load() > park);
        const uint32_t trimmed = ch.fallback_ticks.load();
        f.setFloat(srv::kTrim, 0.0F);
        CHECK(ch.fallback_ticks.load() == park);

        // A DriverFault drops it to 0 until the fault clears.
        ch.fail_write = true;
        REQUIRE(f.send(0.6F));
        f.tick();
        REQUIRE(active(codes::kDriverFault));
        CHECK(ch.fallback_ticks.load() == 0U);
        ch.fail_write = false;
        f.tick();
        REQUIRE_FALSE(active(codes::kDriverFault));
        CHECK(ch.fallback_ticks.load() == park);
        REQUIRE(f.c.acknowledgeFault().ok());

        // An invalid config drops it to 0; fixed, it returns.
        f.set(srv::kMinPulseUs, 2000);
        REQUIRE(active(codes::kConfigInvalid));
        CHECK(ch.fallback_ticks.load() == 0U);
        f.set(srv::kMinPulseUs, 1000);
        CHECK(ch.fallback_ticks.load() == park);

        // stop_pwm has none.
        f.set(srv::kDisarmMode, 0);
        CHECK(ch.fallback_ticks.load() == 0U);
        CHECK(trimmed != park);
    }

    SUBCASE("a fault the monitor raises: the monitor never calls setFallback; the fault holds the fallback at 0 until a park write succeeds")
    {
        ServoFixture f(ServoOptions{
            .extra = {
                {srv::kDisarmMode, 1},
                {srv::kParkPosition, defs::f32Bits(0.25F)},
            },
        });
        auto &ch = channels[0];
        const uint32_t park = ch.fallback_ticks.load();
        REQUIRE(park > 0U);
        f.arm();
        REQUIRE(f.send(0.5F));
        f.tick();
        const uint32_t calls = ch.fallbacks.load();

        // The park write fails on the monitor: it stops and raises DriverFault,
        // but leaves the fallback to the owning loop.
        ch.fail_write = true;
        {
            core_os::RealtimeScope rt(true);
            f.servo().emergencyStop();
        }
        REQUIRE(active(codes::kDriverFault));
        CHECK(ch.fallbacks.load() == calls);
        CHECK(ch.fallback_ticks.load() == park);

        // While the park write keeps failing, DriverFault stays raised (a stop
        // that succeeds doesn't clear it) and the loop publishes 0, steadily.
        f.tick();
        CHECK(ch.fallback_ticks.load() == 0U);
        const uint32_t zero_calls = ch.fallbacks.load();
        for (int i = 0; i < 4; ++i) {
            f.tick();
            CHECK(active(codes::kDriverFault));
            CHECK(ch.stopped.load());
            CHECK(ch.fallback_ticks.load() == 0U);
        }
        CHECK(ch.fallbacks.load() == zero_calls);

        // The first park write that succeeds clears it.
        ch.fail_write = false;
        f.tick();
        REQUIRE_FALSE(active(codes::kDriverFault));
        CHECK_FALSE(ch.stopped.load());
        CHECK(ch.fallback_ticks.load() == park);
        REQUIRE(f.c.acknowledgeFault().ok());
    }
}

TEST_CASE("A second instantiation of the servo logic uses its own backend factory and diag codes")
{
    ServoFixture f(ServoOptions{.test_traits = true});
    REQUIRE_FALSE(f.c.instancesFailed());
    auto &ch = channels[0];
    CHECK(ch.pwm_freq_hz == 333); // its own factory, not the saved 50 Hz
    CHECK(ch.stopped.load());
    f.arm();
    REQUIRE(f.send(0.2F));
    f.tick();
    CHECK_FALSE(ch.stopped.load());
    CHECK(f.getBool(srv::kOutputActive));

    SUBCASE("a failed write raises the traits' DriverFault")
    {
        ch.fail_write = true;
        REQUIRE(f.send(0.3F));
        f.tick();
        CHECK(active(defs::diag::codes::actuator_pwm_dir::kDriverFault));
        CHECK(ch.stopped.load());
        ch.fail_write = false;
        f.tick();
        CHECK_FALSE(active(defs::diag::codes::actuator_pwm_dir::kDriverFault));
        REQUIRE(f.c.acknowledgeFault().ok());
    }
    SUBCASE("an invalid config raises the traits' ConfigInvalid")
    {
        f.c.disarm();
        f.tick();
        f.set(srv::kMinPulseUs, 2000);
        CHECK(active(defs::diag::codes::feedback_quadrature::kReadFailed));
        f.set(srv::kMinPulseUs, 1000);
        CHECK_FALSE(active(defs::diag::codes::feedback_quadrature::kReadFailed));
    }
    SUBCASE("its actions are the traits' ids")
    {
        CHECK(f.runServoAction(srv::kRelease).ok());
        CHECK_FALSE(f.getBool(srv::kOutputActive));
        CHECK(f.runServoAction(srv::kPark).ok());
    }
    SUBCASE("the backend is polled once per tick from the loop")
    {
        const uint32_t before = ch.polls.load();
        f.tick(5);
        CHECK(ch.polls.load() == before + 5U);
        f.c.disarm();
        f.tick(2); // disarmed ticks poll too
        CHECK(ch.polls.load() == before + 7U);
    }
}

TEST_CASE("Servo real-time guard: zero heap allocations or blocking across tick, arm, stop, actions, and hooks")
{
    ServoFixture f(ServoOptions{
        .loop_rate_hz = 100,
        .extra = {{srv::kMaxSpeed, defs::f32Bits(5.0F)}},
    });
    const uint64_t violations_before = core_os::realtimeViolations();

    // ARM transition + ticks + commands + live trim + live max_speed + park + release + emergencyStop + disarm.
    f.arm();
    REQUIRE(f.send(0.6F));
    f.tick(5);
    f.setFloat(srv::kTrim, 0.1F);
    f.setFloat(srv::kMaxSpeed, 8.0F);
    f.tick(3);
    REQUIRE(f.runServoAction(srv::kPark).ok());
    f.tick(3);
    REQUIRE(f.runServoAction(srv::kRelease).ok());
    f.tick(2);
    {
        core_os::RealtimeScope rt(true);
        f.servo().emergencyStop();
    }
    f.c.disarm();
    f.tick(2);

    // ConfigInvalid raise/clear hook runs inside Loop::runTick's RealtimeScope.
    f.set(srv::kMinPulseUs, 2200);
    f.set(srv::kMinPulseUs, 1000);

    CHECK(core_os::realtimeViolations() == violations_before);
}

TEST_CASE("The servo backend takes the channel and timer it is given and no other (D-87, D-70)")
{
    fake_servo_hw::reset();
    core_os::Err err = 0;
    auto a = mod_servo::hw::openServoPwm(3, 1, 4, 50, err);
    REQUIRE(a);
    CHECK(fake_servo_hw::channels[3].open.load());
    CHECK(fake_servo_hw::channels[3].timer_index == 1);
    // A taken channel, a timer at another frequency, and ones the S3 lacks.
    CHECK_FALSE(mod_servo::hw::openServoPwm(3, 2, 5, 50, err));
    CHECK(err == fake_servo_hw::kErrBusy);
    CHECK_FALSE(mod_servo::hw::openServoPwm(4, 1, 5, 100, err));
    CHECK(err == fake_servo_hw::kErrBusy);
    CHECK_FALSE(mod_servo::hw::openServoPwm(8, 0, 5, 50, err));
    CHECK(err == fake_servo_hw::kErrInvalidArg);
    CHECK_FALSE(mod_servo::hw::openServoPwm(4, 4, 5, 50, err));
    CHECK(err == fake_servo_hw::kErrInvalidArg);
    CHECK_FALSE(mod_servo::hw::openServoPwm(4, drivelink::protocol::defs::kNoUnit, 5, 50, err));
    CHECK(err == fake_servo_hw::kErrInvalidArg);
    // Channels naming one timer at its frequency share it.
    auto b = mod_servo::hw::openServoPwm(4, 1, 5, 50, err);
    REQUIRE(b);
    CHECK(fake_servo_hw::timers[1].ref_count == 2);
    a.reset();
    CHECK(fake_servo_hw::timers[1].ref_count == 1);
    b.reset();
    CHECK(fake_servo_hw::activeTimerCount() == 0);
    // A released timer takes a new frequency.
    CHECK(mod_servo::hw::openServoPwm(3, 1, 4, 100, err));
}
