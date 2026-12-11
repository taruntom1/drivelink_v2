// link.aux (mod_aux_link) and bus.sim (mod_bus) in a Core: the node's binds,
// signals and diag codes, NRST, the rate-limited records, the paused-action
// rule, and a simulated aux coming, going and losing exchanges. Ticks run
// through Loop::runTick, so the real-time guard covers a real-time loop.
// The clock is the real one: timeouts are waited out with short sleeps.

#include "doctest.h"

#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <thread>
#include <vector>

#include "bus_sim.hpp"
#include "core/core.hpp"
#include "core/persistence.hpp"
#include "core_os/native_boot.hpp"
#include "core_os/native_diag.hpp"
#include "core_os/native_task.hpp"
#include "diag_table.hpp"
#include "drivelink/protocol/gen/type_actuator_mock.hpp"
#include "drivelink/protocol/gen/type_bus_sim.hpp"
#include "drivelink/protocol/gen/type_imu_mock.hpp"
#include "drivelink/protocol/gen/type_link_aux.hpp"
#include "drivelink/protocol/gen/type_loop.hpp"
#include "mod_aux_link/module.hpp"
#include "mod_mock/modules.hpp"
#include "native_reset_line.hpp"

namespace {

namespace defs = drivelink::protocol::defs;
namespace la = defs::link_aux;
namespace bs = defs::bus_sim;
namespace lp = defs::loop;
namespace codes = defs::diag::codes::link_aux;
using mod_aux_link::LinkState;

constexpr uint8_t kLink = la::kTypeId;
constexpr uint8_t kBus = bs::kTypeId;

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
    bool realtime = false;
    uint8_t transport = 1; ///< bus.sim: 1 SPI, 2 I2C
    uint16_t present_mask = 0xFFFF;
    uint16_t loss_permille = 0;
    uint8_t node_id = 0;
    uint8_t nrst = defs::kNoGpio;
    uint16_t timeout_ms = 0;
    bool wire_bus = true;
    bool with_imu = false; ///< an imu.mock (paused actions) on the same loop
};

std::array<const core::ModuleType *, 6> moduleTypes()
{
    return {&mod_bus::sim::kBusSimType, &mod_aux_link::kAuxLinkType, mod_mock::kTypes[0], mod_mock::kTypes[1],
            mod_mock::kTypes[2], mod_mock::kTypes[3]};
}

/// Loop 0 with bus.sim (instance 0) and link.aux (instance 0) on it; loop 1
/// (real-time) with an actuator.mock whose input a command group targets,
/// which ARM needs.
struct Fixture {
    Manual manual;
    core_os::KvStore store;
    core::Core c{core::CoreConfig{}};
    std::array<const core::ModuleType *, 6> types = moduleTypes();

    explicit Fixture(const Options &o = {})
    {
        std::vector<core::persist::StoredInstance> layout(3);
        layout[0].type_id = defs::kLoopTypeId;
        layout[0].loop = core::kNoLoop;
        std::snprintf(layout[0].label, sizeof(layout[0].label), "loop0");
        layout[0].pairs = {{lp::kRateHz, 100}, {lp::kRealtime, o.realtime ? 1U : 0U}};

        layout[1].type_id = kBus;
        layout[1].loop = 0;
        std::snprintf(layout[1].label, sizeof(layout[1].label), "bus");
        layout[1].pairs = {{bs::kTransport, o.transport},
                           {bs::kPresentMask, o.present_mask},
                           {bs::kLossPermille, o.loss_permille}};

        layout[2].type_id = kLink;
        layout[2].loop = 0;
        std::snprintf(layout[2].label, sizeof(layout[2].label), "aux0");
        layout[2].pairs = {{la::kNodeId, o.node_id}, {la::kNrst, o.nrst}, {la::kTimeoutMs, o.timeout_ms}};
        if (o.wire_bus) {
            layout[2].pairs.push_back({la::kBus, defs::wiringRef(kBus, 0)});
        }
        core::persist::StoredInstance loop1{};
        loop1.type_id = defs::kLoopTypeId;
        loop1.instance = 1;
        loop1.loop = core::kNoLoop;
        std::snprintf(loop1.label, sizeof(loop1.label), "loop1");
        loop1.pairs = {{lp::kRateHz, 100}, {lp::kRealtime, 1}};
        layout.push_back(loop1);
        core::persist::StoredInstance motor{};
        motor.type_id = defs::actuator_mock::kTypeId;
        motor.loop = 1;
        std::snprintf(motor.label, sizeof(motor.label), "motor");
        layout.push_back(motor);
        if (o.with_imu) {
            core::persist::StoredInstance imu{};
            imu.type_id = defs::imu_mock::kTypeId;
            imu.loop = 0;
            std::snprintf(imu.label, sizeof(imu.label), "imu");
            layout.push_back(imu);
        }
        REQUIRE(core::persist::saveConfig(store, 1, layout, {}).ok());
        REQUIRE(c.init(types).ok());
        REQUIRE(c.boot(core::prepareBoot(store, drivelink::hwcaps::kBoardEsp32s3Devkit)).ok());
        const core::Ref input{defs::actuator_mock::kTypeId, 0, defs::actuator_mock::kDuty};
        REQUIRE(c.groups().stageConfig(core::GroupKind::Command, 0, 1, 1, {&input, 1}).ok());
        c.loop(1).runTick(1);
        REQUIRE(c.groups().complete(core::GroupKind::Command, 0, 0).ok());
        REQUIRE(c.start().ok());
    }

    void tick(unsigned n = 1)
    {
        for (unsigned i = 0; i < n; ++i) {
            c.loop(0).runTick(1);
            c.loop(1).runTick(1);
        }
    }

    /// Tick for `ms` of real time (a tick about every millisecond).
    void tickFor(int ms)
    {
        const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
        while (std::chrono::steady_clock::now() < until) {
            tick();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }

    bool tickUntil(LinkState state, int max_ticks = 600)
    {
        for (int i = 0; i < max_ticks; ++i) {
            if (linkState() == state) {
                return true;
            }
            tick();
        }
        return linkState() == state;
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

    core::Status armNow()
    {
        const core::Status st = c.arm();
        INFO("arm: result ", static_cast<int>(st.result), " detail ", static_cast<int>(st.detail));
        CHECK(st.ok());
        return st;
    }

    LinkState linkState() const { return static_cast<LinkState>(bits(kLink, la::kState)); }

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

    bool running(uint8_t type) const
    {
        const auto *r = c.findRecord(type, 0);
        return r != nullptr && r->state == core::InstanceState::Running;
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

std::vector<core_os::native::RecordedReport> reports(defs::diag::Code code)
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

TEST_CASE("link.aux on bus.sim reaches cyclic and arms (SPI and I2C)")
{
    for (const bool i2c : {false, true}) {
        CAPTURE(i2c);
        Options o;
        o.transport = i2c ? 2 : 1;
        o.node_id = i2c ? 0x0A : 3;
        Fixture f(o);
        REQUIRE(f.running(kBus));
        REQUIRE(f.running(kLink));
        CHECK(active(codes::kLinkDown));
        CHECK(f.c.arm().detail == core::Detail::BlocksArm);
        REQUIRE(f.tickUntil(LinkState::Cyclic));
        f.tick();
        CHECK_FALSE(active(codes::kLinkDown));
        CHECK_FALSE(active(codes::kVersionMismatch));
        CHECK_FALSE(active(codes::kTimeoutTooShort));
        CHECK(f.bits(kLink, la::kLinkVersion) == 3U);
        CHECK(f.bits(kLink, la::kFwVersion) == 0x000701U);
        CHECK(f.bits(kLink, la::kBuildId) == 0x51A0C0DEU);
        CHECK(f.bits(kLink, la::kMcu) == 1U);
        CHECK(f.bits(kLink, la::kTransport) == (i2c ? 2U : 1U));
        CHECK(f.bits(kLink, la::kProgram) == 0U);
        CHECK(f.bits(kLink, la::kResetCount) == 0U);
        CHECK(f.bits(kLink, la::kLastRefusal) == 0U);
        // 100 Hz: 3 periods + 5 ms + one exchange, rounded up.
        CHECK(f.bits(kLink, la::kEffectiveTimeoutMs) == (i2c ? 38U : 36U));
        CHECK(f.bits(kLink, la::kGoodCycles) > 0U);
        CHECK(f.bits(kBus, bs::kExchanges) > 0U);
        REQUIRE(f.armNow().ok());
        const uint32_t good = f.bits(kLink, la::kGoodCycles);
        const uint32_t lost = f.bits(kLink, la::kLostCycles);
        f.tick(50);
        CHECK(f.c.armStatus() == core::ArmStatus::Armed);
        CHECK(f.bits(kLink, la::kGoodCycles) == good + 50U);
        CHECK(f.bits(kLink, la::kLostCycles) == lost);
        CHECK(f.bits(kLink, la::kReplyAgeUs) < 20000U);
        f.c.disarm();
        f.tick();
    }
}

TEST_CASE("link.aux on a real-time loop: cyclic and armed, allocation-free")
{
    Options o;
    o.realtime = true;
    Fixture f(o);
    REQUIRE(f.tickUntil(LinkState::Cyclic));
    f.tick();
    REQUIRE(f.armNow().ok());
    f.tick(100);
    CHECK(f.c.armStatus() == core::ArmStatus::Armed);
    CHECK(f.linkState() == LinkState::Cyclic);
}

TEST_CASE("link.aux without an aux: LinkDown blocks ARM")
{
    Options o;
    o.present_mask = 0;
    Fixture f(o);
    f.tick(200);
    CHECK(f.linkState() == LinkState::Down);
    CHECK(active(codes::kLinkDown));
    CHECK(f.c.arm().detail == core::Detail::BlocksArm);
    CHECK(f.bits(kLink, la::kGoodCycles) == 0U);
    CHECK(f.bits(kLink, la::kReplyAgeUs) == UINT32_MAX);
    // The aux appears: the link comes up by itself.
    REQUIRE(f.set(kBus, bs::kPresentMask, 1).ok());
    REQUIRE(f.tickUntil(LinkState::Cyclic));
    f.tick();
    CHECK_FALSE(active(codes::kLinkDown));
    REQUIRE(f.armNow().ok());
}

TEST_CASE("link.aux: an aux vanishing while armed disarms; LinkLost clears after the disarm")
{
    Fixture f;
    REQUIRE(f.tickUntil(LinkState::Cyclic));
    f.tick();
    REQUIRE(f.armNow().ok());
    f.tick();
    REQUIRE(f.set(kBus, bs::kPresentMask, 0).ok());
    // Lost cycles count until the effective timeout passes.
    f.tickFor(80);
    CHECK(f.c.armStatus() == core::ArmStatus::Fault);
    CHECK(active(codes::kLinkDown));
    f.tick(2);
    // The core disarmed; the node saw it and cleared LinkLost, so the Fault
    // can be acknowledged, while LinkDown keeps ARM blocked.
    CHECK_FALSE(active(codes::kLinkLost));
    REQUIRE(f.c.acknowledgeFault().ok());
    CHECK(f.c.arm().detail == core::Detail::BlocksArm);
    CHECK(f.bits(kLink, la::kLostCycles) > 0U);

    // A fresh aux comes back: a new session, the reset recorded.
    REQUIRE(f.set(kBus, bs::kPresentMask, 0xFFFF).ok());
    REQUIRE(f.tickUntil(LinkState::Cyclic));
    f.tick();
    CHECK(f.bits(kLink, la::kResetCount) == 1U);
    const auto resets = reports(codes::kAuxReset);
    REQUIRE(resets.size() == 1U);
    CHECK(resets[0].arg0 != resets[0].arg1);
    CHECK(resets[0].instance == 0U);
    REQUIRE(f.armNow().ok());
}

TEST_CASE("bus.sim: simChannel and setSimEncoder follow present_mask, from another thread too")
{
    CHECK_FALSE(mod_bus::sim::setSimEncoder(0, 0, 1)); // no bus.sim running
    {
        Fixture f;
        REQUIRE(f.tickUntil(LinkState::Cyclic));
        mod_bus::sim::SimChannelState state;
        REQUIRE(mod_bus::sim::simChannel(0, 0, state));
        CHECK_FALSE(state.open); // no channels yet (Phase 5b)
        REQUIRE(mod_bus::sim::setSimEncoder(0, 1, 1234));
        REQUIRE(mod_bus::sim::simChannel(0, 1, state));
        CHECK(state.encoder_count == 1234);
        CHECK_FALSE(mod_bus::sim::simChannel(0, drivelink::protocol::aux_link::kMaxChannels, state));
        CHECK_FALSE(mod_bus::sim::simChannel(1, 0, state)); // no node attached there

        // A plant thread reads and writes while the loop removes and boots
        // the aux.
        std::atomic<bool> stop{false};
        std::atomic<int> calls{0};
        std::thread plant([&] {
            mod_bus::sim::SimChannelState s;
            while (!stop.load()) {
                (void)mod_bus::sim::simChannel(0, 0, s);
                (void)mod_bus::sim::setSimEncoder(0, 1, 7);
                calls.fetch_add(1);
            }
        });
        for (int i = 0; i < 20; ++i) {
            REQUIRE(f.set(kBus, bs::kPresentMask, (i % 2) != 0 ? 0xFFFFU : 0U).ok());
            f.tick(3);
        }
        stop.store(true);
        plant.join();
        CHECK(calls.load() > 0);
        REQUIRE(f.set(kBus, bs::kPresentMask, 0).ok());
        f.tick();
        CHECK_FALSE(mod_bus::sim::simChannel(0, 0, state));
    }
    // Destroyed: no bus.sim is listed any more.
    mod_bus::sim::SimChannelState state;
    CHECK_FALSE(mod_bus::sim::simChannel(0, 0, state));
}

TEST_CASE("link.aux: records are capped at one per second per code")
{
    Fixture f;
    REQUIRE(f.tickUntil(LinkState::Cyclic));
    for (int i = 0; i < 2; ++i) {
        REQUIRE(f.set(kBus, bs::kPresentMask, 0).ok());
        f.tick(3);
        REQUIRE(f.set(kBus, bs::kPresentMask, 0xFFFF).ok());
        REQUIRE(f.tickUntil(LinkState::Cyclic));
    }
    CHECK(f.bits(kLink, la::kResetCount) == 2U);
    CHECK(reports(codes::kAuxReset).size() == 1U);
    CHECK(core_os::native::counterTotal(codes::kRecordsDropped, 0) == 1U);
}

TEST_CASE("link.aux: loss_permille loses cycles without dropping the link")
{
    Options o;
    o.loss_permille = 100;
    Fixture f(o);
    REQUIRE(f.tickUntil(LinkState::Cyclic, 2000));
    const uint32_t lost = f.bits(kLink, la::kLostCycles);
    f.tick(400);
    CHECK(f.linkState() == LinkState::Cyclic);
    CHECK(f.bits(kBus, bs::kDropped) > 0U);
    // Each dropped exchange loses its own cycle; the one after it carries a
    // reply that echoes no request the aux got.
    CHECK(f.bits(kLink, la::kLostCycles) - lost >= 40U);
    CHECK(f.bits(kLink, la::kLostCycles) - lost <= 80U);
    CHECK(core_os::native::counterTotal(codes::kReplyCrcError, 0) +
              core_os::native::counterTotal(codes::kReplySeqError, 0) >
          0U);
}

TEST_CASE("link.aux: timeout_ms, the floor and TimeoutTooShort")
{
    Options o;
    o.timeout_ms = 20; // the floor at 100 Hz is 36 ms
    Fixture f(o);
    REQUIRE(f.tickUntil(LinkState::Cyclic));
    f.tick();
    CHECK(f.bits(kLink, la::kEffectiveTimeoutMs) == 20U);
    CHECK(active(codes::kTimeoutTooShort));
    CHECK(f.c.arm().detail == core::Detail::BlocksArm);
    // A longer timeout is sent by a new CONFIGURE (disarmed), and fits.
    REQUIRE(f.set(kLink, la::kTimeoutMs, 200).ok());
    f.tick();
    CHECK(f.bits(kLink, la::kEffectiveTimeoutMs) == 200U);
    CHECK_FALSE(active(codes::kTimeoutTooShort));
    REQUIRE(f.tickUntil(LinkState::Cyclic));
    f.tick();
    REQUIRE(f.armNow().ok());
    // Locked while armed.
    CHECK(f.set(kLink, la::kTimeoutMs, 300).result == core::Result::Armed);
}

TEST_CASE("link.aux start: InitFailed stages and NRST held released")
{
    SUBCASE("no bus")
    {
        Options o;
        o.wire_bus = false;
        Fixture f(o);
        CHECK_FALSE(f.running(kLink));
        const auto fails = reports(codes::kInitFailed);
        REQUIRE(fails.size() == 1U);
        CHECK(fails[0].arg0 == 1U);
    }
    SUBCASE("a node id the bus cannot reach")
    {
        Options o;
        o.node_id = 16; // bus.sim on SPI: 0..15
        Fixture f(o);
        CHECK_FALSE(f.running(kLink));
        const auto fails = reports(codes::kInitFailed);
        REQUIRE(fails.size() == 1U);
        CHECK(fails[0].arg0 == 2U);
    }
    SUBCASE("NRST")
    {
        Options o;
        o.nrst = 21;
        {
            Fixture f(o);
            REQUIRE(f.running(kLink));
            CHECK(mod_aux_link::native::resetLine(21) == mod_aux_link::native::ResetLineState::Released);
            REQUIRE(f.tickUntil(LinkState::Cyclic));
        }
        CHECK(mod_aux_link::native::resetLine(21) == mod_aux_link::native::ResetLineState::Closed);
        mod_aux_link::native::failNextResetLine();
        Fixture f(o);
        CHECK_FALSE(f.running(kLink));
        const auto fails = reports(codes::kInitFailed);
        REQUIRE(fails.size() == 1U);
        CHECK(fails[0].arg0 == 3U);
        CHECK(fails[0].err == -1);
        // The node id was released again: nothing holds it.
        CHECK(f.running(kBus));
    }
}

TEST_CASE("Paused actions: refused while armed on a loop that hosts link.aux, allowed disarmed")
{
    Options o;
    o.with_imu = true;
    Fixture f(o);
    REQUIRE(f.running(defs::imu_mock::kTypeId));
    CHECK(f.c.loop(0).refusesPauseWhileArmed());
    CHECK_FALSE(f.c.loop(0).realtime());
    const core::Ref reset{defs::imu_mock::kTypeId, 0, defs::imu_mock::kReset};
    core::ActionOut out;
    f.c.params().setArmed(true);
    const core::Status refused = f.c.runAction(reset, {}, out);
    CHECK(refused.result == core::Result::Armed);
    CHECK(refused.detail == core::Detail::LockedWhileArmed);
    f.c.params().setArmed(false);
    std::atomic<bool> done{false};
    core::Status status;
    std::thread config([&] {
        status = f.c.runAction(reset, {}, out);
        done.store(true, std::memory_order_release);
    });
    while (!done.load(std::memory_order_acquire)) {
        f.tick();
        std::this_thread::sleep_for(std::chrono::microseconds(100));
    }
    config.join();
    CHECK(status.ok());
}

TEST_CASE("Paused actions: a non-real-time loop without link.aux still allows them armed")
{
    Manual manual;
    core_os::KvStore store;
    core::Core c{core::CoreConfig{}};
    const auto types = moduleTypes();
    std::vector<core::persist::StoredInstance> layout(2);
    layout[0].type_id = defs::kLoopTypeId;
    layout[0].loop = core::kNoLoop;
    std::snprintf(layout[0].label, sizeof(layout[0].label), "loop0");
    layout[0].pairs = {{lp::kRateHz, 100}, {lp::kRealtime, 0}};
    layout[1].type_id = defs::imu_mock::kTypeId;
    layout[1].loop = 0;
    std::snprintf(layout[1].label, sizeof(layout[1].label), "imu");
    REQUIRE(core::persist::saveConfig(store, 1, layout, {}).ok());
    REQUIRE(c.init(types).ok());
    REQUIRE(c.boot(core::prepareBoot(store, drivelink::hwcaps::kBoardEsp32s3Devkit)).ok());
    REQUIRE(c.start().ok());
    CHECK_FALSE(c.loop(0).refusesPauseWhileArmed());
    c.params().setArmed(true);
    const core::Ref reset{defs::imu_mock::kTypeId, 0, defs::imu_mock::kReset};
    core::ActionOut out;
    std::atomic<bool> done{false};
    core::Status status;
    std::thread config([&] {
        status = c.runAction(reset, {}, out);
        done.store(true, std::memory_order_release);
    });
    while (!done.load(std::memory_order_acquire)) {
        c.loop(0).runTick(1);
        std::this_thread::sleep_for(std::chrono::microseconds(100));
    }
    config.join();
    CHECK(status.ok());
    c.params().setArmed(false);
}
