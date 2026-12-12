#include "doctest.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <utility>
#include <vector>

#include "bus_master/spi_transfer.hpp"
#include "core/core.hpp"
#include "core/persistence.hpp"
#include "core/ram_estimate.hpp"
#include "core/registry.hpp"
#include "core_os/clock.hpp"
#include "core_os/native_boot.hpp"
#include "core_os/native_diag.hpp"
#include "drivelink/protocol/gen/diag_codes.hpp"
#include "drivelink/protocol/gen/type_bus_i2c.hpp"
#include "drivelink/protocol/gen/type_bus_spi.hpp"
#include "drivelink/protocol/gen/type_link_aux.hpp"
#include "drivelink/protocol/gen/type_loop.hpp"
#include "fake_bus_master.hpp"
#include "hardware_bus_logic.hpp"
#include "i2c_recovery.hpp"
#include "mod_aux_link/module.hpp"
#include "mod_bus/i2c_ports.hpp"
#include "mod_bus/modules.hpp"
#include "mod_imu_bno055/bus.hpp"

namespace {

namespace defs = drivelink::protocol::defs;
namespace codes = defs::diag::codes;
using mod_bus::ExchangeStatus;

constexpr std::array<uint8_t, 4> kRequest{1, 2, 3, 4};

// Boot the real module from a saved layout. Its owning loop stays gated so
// tests can drive exchanges and recovery with an explicit tick time.
struct BusFixture {
    core_os::KvStore store;
    core::Core controller{core::CoreConfig{}};
    core::Instance *instance = nullptr;
    mod_bus::Bus *bus = nullptr;

    BusFixture(const core::ModuleType &type, bool realtime, std::vector<core::ParamPair> pins)
    {
        core_os::native::resetBootInfo();
        core_os::native::resetRecordedDiag();
        fake_bus_master::spi = {};
        fake_bus_master::i2c = {};

        std::array<core::persist::StoredInstance, 2> layout{};
        layout[0].type_id = defs::loop::kTypeId;
        layout[0].loop = core::kNoLoop;
        std::snprintf(layout[0].label, sizeof(layout[0].label), "loop");
        layout[0].pairs = {{defs::loop::kRateHz, 100}, {defs::loop::kRealtime, realtime ? 1U : 0U}};
        layout[1].type_id = type.desc.type_id;
        std::snprintf(layout[1].label, sizeof(layout[1].label), "bus");
        layout[1].pairs = std::move(pins);
        const std::array types{&type};
        REQUIRE(core::persist::saveConfig(store, 1, layout, {}).ok());
        REQUIRE(controller.init(types).ok());
        REQUIRE(controller.boot(core::prepareBoot(store, drivelink::hwcaps::kBoardEsp32s3Devkit)).ok());
        const auto *record = controller.findRecord(type.desc.type_id, 0);
        REQUIRE(record != nullptr);
        REQUIRE(record->object != nullptr);
        instance = record->object.get();
        bus = static_cast<mod_bus::Bus *>(instance->queryInterface(mod_bus::kBusInterface));
        REQUIRE(bus != nullptr);
    }

    void tick(int64_t now_us)
    {
        const core::TickContext tick{.now_us = now_us, .dt_s = .01F, .elapsed = 1, .period_us = 10'000};
        instance->tick(tick);
        instance->endTick(tick);
    }
};

struct I2cFixture : BusFixture {
    I2cFixture() : BusFixture(mod_bus::kI2cType, false, {{defs::bus_i2c::kUnit, 0}, {defs::bus_i2c::kSda, 4}, {defs::bus_i2c::kScl, 5}}) {}
};

struct FakeI2c {
    uint8_t low = 0;
    int32_t close_error = 0;
    int32_t reopen_error = 0;
    mod_bus::I2cClearResult clear{};
    std::vector<char> calls;

    int32_t close() { calls.push_back('c'); return close_error; }
    int32_t reopen() { calls.push_back('r'); return reopen_error; }
    mod_bus::I2cClearResult clearLines()
    {
        calls.push_back('g');
        low = clear.low;
        return clear;
    }
    uint8_t lowLines() const { return low; }
};

struct FakeClearPins {
    unsigned release_after = 3;
    unsigned pulses = 0;
    unsigned stops = 0;
    uint32_t waited_us = 0;
    bool hold_scl = false;
    bool scl_released = true;
    bool sda_released = true;

    void setScl(bool released)
    {
        if (!scl_released && released && !hold_scl && sda_released) {
            ++pulses;
        }
        scl_released = released;
    }
    void setSda(bool released)
    {
        if (!sda_released && released && sclHigh() && pulses >= release_after) {
            ++stops;
        }
        sda_released = released;
    }
    bool sclHigh() const { return scl_released && !hold_scl; }
    bool sdaHigh() const { return sda_released && pulses >= release_after; }
    void delayUs(uint32_t us) { waited_us += us; }
};

} // namespace

TEST_CASE("The SPI bus retains a pending exchange across node reattachment")
{
    using namespace fake_bus_master;
    {
        namespace d = defs::bus_spi;
        BusFixture fixture(mod_bus::kSpiType, true,
                           {{d::kUnit, 3}, {d::kSclk, 10}, {d::kMosi, 11}, {d::kMiso, 12}, {d::kCs0, 13}});
        auto &bus = *fixture.bus;
        CHECK(spi.unit == 3); // the unit the layout names, SPI3
        REQUIRE(bus.attach(0));
        REQUIRE(bus.start(0, kRequest, kRequest.size()));
        CHECK(bus.poll(0).status == ExchangeStatus::Pending);

        bus.detach(0);
        CHECK(bus.poll(0).status == ExchangeStatus::Idle);
        CHECK(spi.polls == 1);
        REQUIRE(bus.attach(0));
        CHECK_FALSE(bus.start(0, kRequest, kRequest.size()));
        spi.ready = true;
        spi.edge_us = 1'234;
        const auto done = bus.poll(0);
        CHECK(done.status == ExchangeStatus::Done);
        CHECK(std::ranges::equal(done.rx, kSpiReply));
        CHECK(done.have_start);
        CHECK(done.start_us == 1'234);
        bus.detach(0);
        REQUIRE(bus.attach(0));
        CHECK(bus.poll(0).start_us == done.start_us);
        CHECK(spi.polls == 2);

        REQUIRE(bus.start(0, kRequest, kRequest.size()));
        spi.close_errors = 2;
    }
    CHECK(spi.closed_pending);
    CHECK(core_os::native::counterTotal(codes::bus_spi::kDriverErrors, 0) == 2);
}

TEST_CASE("The I2C bus counts aborts and timeouts without reopening for absent replies")
{
    using namespace fake_bus_master;
    I2cFixture fixture;
    auto &bus = *fixture.bus;
    REQUIRE(bus.attach(0x28));
    i2c.calls.clear();

    i2c.transfer_error = kAborted;
    REQUIRE(bus.start(0x28, kRequest, 2));
    CHECK(bus.poll(0x28).status == ExchangeStatus::Failed);
    CHECK(core_os::native::counterTotal(codes::bus_i2c::kTransferAborted, 0) == 1);
    fixture.tick(core_os::nowUs() + 500'000);

    i2c.transfer_error = kTimeout;
    REQUIRE(bus.start(0x28, kRequest, 2));
    CHECK(bus.poll(0x28).status == ExchangeStatus::Failed);
    CHECK(core_os::native::counterTotal(codes::bus_i2c::kTimeouts, 0) == 1);
    CHECK(core_os::native::counterTotal(codes::bus_i2c::kDriverErrors, 0) == 0);
    fixture.tick(core_os::nowUs() + 1'000'000);
    CHECK(i2c.calls.empty());
}

TEST_CASE("The I2C bus clears held lines before reopening and restores only attached peers")
{
    using namespace fake_bus_master;
    using enum I2cOperation;
    I2cFixture fixture;
    auto &bus = *fixture.bus;
    REQUIRE(bus.attach(0x28));
    REQUIRE(bus.attach(0x29));
    REQUIRE(bus.attach(0x30));
    bus.detach(0x29);
    i2c.calls.clear();

    std::vector<I2cCall> expected{{Remove, 0x28}, {Remove, 0x30}, {Close}};
    unsigned clears = 0;
    SUBCASE("A driver failure on released lines only reopens") {}
    SUBCASE("A line held after the transfer takes priority over reopening") {
        i2c.low_after_transfer = bus_master::kSdaLow;
        expected.push_back({Clear});
        clears = 1;
    }
    expected.insert(expected.end(), {{Open}, {Add, 0x28}, {Add, 0x30}});

    i2c.transfer_error = kDriverError;
    REQUIRE(bus.start(0x28, kRequest, 2));
    CHECK(bus.poll(0x28).status == ExchangeStatus::Failed);
    CHECK_FALSE(bus.start(0x30, kRequest, 2));
    CHECK(core_os::native::counterTotal(codes::bus_i2c::kDriverErrors, 0) == 1);
    fixture.tick(core_os::nowUs());
    CHECK(i2c.calls == expected);
    CHECK(core_os::native::counterTotal(codes::bus_i2c::kRecoveries, 0) == clears);
    CHECK(core_os::native::counterTotal(codes::bus_i2c::kBusRecreated, 0) == 1);

    i2c.transfer_error = core_os::kOk;
    i2c.low_after_transfer = 0;
    CHECK_FALSE(bus.start(0x29, kRequest, 2));
    for (const uint8_t address : {0x28, 0x30}) {
        REQUIRE(bus.start(address, kRequest, 2));
        const auto result = bus.poll(address);
        CHECK(result.status == ExchangeStatus::Done);
        CHECK(std::ranges::equal(result.rx, std::array{kI2cReplyByte, kI2cReplyByte}));
        CHECK(result.have_start);
        CHECK(result.start_us == kI2cCallUs + 33);
    }
}

TEST_CASE("Hardware bus estimates use packed SPI lengths and I2C wire overhead")
{
    CHECK(mod_bus::spiTimeUs(10'000'000, 144, 176) == 167);
    CHECK(mod_bus::spiTimeUs(10'000'000, 24, 25) == 49);
    CHECK(mod_bus::i2cTimeUs(400'000, 29, 13) == 1128);
    CHECK(mod_bus::i2cTimeUs(400'000, 61, 45) == 2568);
    CHECK(mod_bus::i2cTimeUs(100'000, 29, 13) > 4'000);
    CHECK_FALSE(mod_bus::validI2cNode(0x07));
    CHECK(mod_bus::validI2cNode(0x08));
    CHECK_FALSE(mod_bus::validI2cNode(0x39));
    CHECK(mod_bus::validI2cNode(0x77));
    CHECK_FALSE(mod_bus::validI2cNode(0x78));
}

TEST_CASE("Hardware bus budget sums nodes and clears when runtime or rate permits")
{
    mod_bus::BusBudget budget;
    CHECK_FALSE(budget.overloaded(1000, 1100));
    budget.set(0, 105);
    budget.set(1, 295);
    CHECK_FALSE(budget.overloaded(1000, 200)); // exactly half the remaining 800 us
    CHECK(budget.overloaded(1000, 201));
    CHECK(budget.overloaded(500, 20));
    CHECK_FALSE(budget.overloaded(2000, 201));
    CHECK(budget.overloaded(1000, 1200));
    budget.set(1, 100); // replace the estimate after the layout changes
    CHECK_FALSE(budget.overloaded(500, 80));
    budget.set(0, 0); // detach after a failed start
    CHECK_FALSE(budget.overloaded(300, 50));
}

TEST_CASE("The bus overload latch clears only after consecutive in-budget ticks")
{
    mod_bus::OverloadLatch latch;
    CHECK_FALSE(latch.update(false, 10'000, 1));
    CHECK(latch.update(true, 10'000, 1));
    for (unsigned i = 0; i < 120; ++i) {
        CHECK(latch.update(i % 2U != 0U, 10'000, 1));
    }
    for (unsigned i = 0; i < 99; ++i) {
        CHECK(latch.update(false, 10'000, 1));
    }
    CHECK(latch.update(false, 10'000, 2)); // a missed period breaks the streak
    for (unsigned i = 0; i < 99; ++i) {
        CHECK(latch.update(false, 10'000, 1));
    }
    CHECK_FALSE(latch.update(false, 10'000, 1));
}

TEST_CASE("SPI CS timestamps require one in-transaction edge, including across wrap")
{
    constexpr int64_t wrap = int64_t{1} << 32U;
    CHECK(bus_master::spiEdgeTime(11, 12, 110, 100, 130) == 110);
    CHECK_FALSE(bus_master::spiEdgeTime(11, 11, 110, 100, 130));
    CHECK_FALSE(bus_master::spiEdgeTime(11, 13, 110, 100, 130));
    CHECK_FALSE(bus_master::spiEdgeTime(11, 12, 99, 100, 130));
    CHECK_FALSE(bus_master::spiEdgeTime(11, 12, 1, 0, wrap + 5));
    CHECK(bus_master::spiEdgeTime(UINT32_MAX, 0, UINT32_MAX - 2, wrap - 8, wrap + 9) == wrap - 3);
}

TEST_CASE("SPI teardown retains DMA storage until the driver relinquishes it")
{
    struct Slot {
        std::array<uint8_t, 4> dma{7};
    };
    auto slot = std::make_unique<Slot>();
    Slot *owned_by_driver = slot.get();
    unsigned removals = 0;
    const auto remove = [&] { ++removals; return true; };
    CHECK_FALSE(bus_master::retireSpiDevice(slot, true, [] { return false; }, remove));
    CHECK_FALSE(slot);
    CHECK(removals == 0);
    slot.reset(owned_by_driver); // the fake driver eventually relinquishes it
    CHECK(slot->dma[0] == 7);
    CHECK(bus_master::retireSpiDevice(slot, true, [] { return true; }, remove));
    CHECK(slot);
    CHECK(removals == 1);
}

TEST_CASE("A bounded I2C reply window evaluates post-abort evidence")
{
    mod_bus::I2cRecovery recovery;
    FakeI2c driver;
    recovery.aborted(10, 100'000);
    const auto round = recovery.round();
    recovery.observed(round, false); // present target sends bad frames
    recovery.aborted(250'000, 100'000); // a different target keeps NACKing
    CHECK(recovery.round() == round);
    recovery.observed(round - 1U, true); // buffered frame from before the abort
    recovery.finishTick(300'009);
    CHECK_FALSE(recovery.blocked());
    recovery.finishTick(300'010);
    CHECK(recovery.blocked());
    CHECK(recovery.service(300'011, 100'000, driver).reopened);
    CHECK(driver.calls == std::vector<char>{'c', 'r'});
    CHECK_FALSE(recovery.blocked());

    // A valid reply during the final poll wins, even if another target failed.
    recovery.observed(recovery.round(), false);
    recovery.observed(recovery.round(), true);
    recovery.finishTick(1'000'000);
    CHECK_FALSE(recovery.blocked());
    recovery.aborted(1'000'000, 1000);
    recovery.aborted(1'200'000, 1000);
    recovery.finishTick(1'300'000); // only aborted transfers
    CHECK_FALSE(recovery.blocked());
}

TEST_CASE("I2C recovery owns the clear and re-open sequence across retries")
{
    mod_bus::I2cRecovery recovery;
    FakeI2c driver;
    recovery.requestClear(bus_master::kSdaLow);
    driver.clear = {-1, bus_master::kSdaLow};
    const auto held = recovery.service(10, 1000, driver);
    CHECK(held.clocked);
    CHECK(held.before == bus_master::kSdaLow);
    CHECK(held.clear.low == bus_master::kSdaLow);
    CHECK_FALSE(held.reopened);
    CHECK(recovery.blocked());
    CHECK_FALSE(recovery.service(11, 1000, driver).clocked);
    CHECK(driver.calls == std::vector<char>{'c', 'g'});

    driver.clear = {};
    driver.reopen_error = -2;
    const auto failed_open = recovery.service(20'010, 1000, driver);
    CHECK(failed_open.clocked);
    CHECK(failed_open.driver_error == -2);
    CHECK(recovery.blocked());
    CHECK_FALSE(recovery.service(40'010, 1000, driver).reopened);
    driver.reopen_error = 0;
    CHECK(recovery.service(1'020'010, 1000, driver).reopened);
    CHECK_FALSE(recovery.blocked());
    CHECK(driver.calls == std::vector<char>{'c', 'g', 'c', 'g', 'c', 'r', 'c', 'r'});
}

TEST_CASE("Open-drain clear clocks a target free and bounds either held line")
{
    FakeClearPins pins;
    SUBCASE("target releases SDA") {
        CHECK(bus_master::clockI2cClear(pins));
        CHECK(pins.pulses == 3);
        CHECK(pins.stops == 1);
    }
    SUBCASE("SDA stays low") {
        pins.release_after = 10;
        CHECK_FALSE(bus_master::clockI2cClear(pins));
        CHECK(pins.pulses == 9);
        CHECK(pins.stops == 0);
    }
    SUBCASE("SCL stays low") {
        pins.hold_scl = true;
        CHECK_FALSE(bus_master::clockI2cClear(pins));
        CHECK(pins.waited_us == 100);
        CHECK(pins.stops == 0);
    }
    CHECK(pins.sda_released);
    CHECK(pins.scl_released);
}

TEST_CASE("I2C port claims report the owner and release after setup failure")
{
    constexpr uint16_t bus = mod_bus::i2cOwner(0x41, 3);
    constexpr uint16_t imu = mod_bus::i2cOwner(0x30, 2);
    mod_bus::I2cPortPool pool;
    mod_bus::I2cPortClaim second;
    uint16_t conflict = 0;
    {
        mod_bus::I2cPortClaim first;
        REQUIRE(first.acquire(pool, 1, bus, conflict));
        CHECK_FALSE(second.acquire(pool, 1, imu, conflict));
        CHECK(conflict == bus);
        CHECK(mod_bus::i2cConflict(1, conflict) == 0x14103);
        mod_bus::I2cPortClaim independent;
        CHECK(independent.acquire(pool, 0, imu, conflict));
    }
    CHECK(second.acquire(pool, 1, imu, conflict));
    CHECK(conflict == 0);
}

TEST_CASE("The IMU uses the shared I2C port pool")
{
    constexpr uint16_t owner = mod_bus::i2cOwner(0x41, 7);
    const mod_imu_bno055::BusConfig config{.unit= 1, .sda = 4, .scl = 5};
    uint16_t conflict = 0;
    core_os::Err err = 0;
    {
        mod_bus::I2cPortClaim bus;
        REQUIRE(bus.acquire(mod_bus::sharedI2cPorts(), 1, owner, conflict));
        CHECK_FALSE(mod_imu_bno055::openBus(config, err, 5, &conflict));
        CHECK(err != 0);
        CHECK(conflict == owner);
    }
    CHECK(mod_imu_bno055::openBus(config, err, 5, &conflict) != nullptr);
    CHECK(err == 0);
    CHECK(conflict == 0);
}

TEST_CASE("Failed I2C driver initialization releases its port before returning")
{
    mod_bus::I2cPortPool pool;
    mod_bus::I2cPortClaim failed;
    uint16_t conflict = 0;
    unsigned setup_attempts = 0;
    CHECK_FALSE(failed.initialize(pool, 0, mod_bus::i2cOwner(0x41, 2), conflict, [&] {
        ++setup_attempts;
        return false;
    }));
    CHECK(setup_attempts == 1);
    mod_bus::I2cPortClaim replacement;
    REQUIRE(replacement.acquire(pool, 0, mod_bus::i2cOwner(0x30, 3), conflict));
    CHECK_FALSE(failed.initialize(pool, 0, mod_bus::i2cOwner(0x41, 2), conflict, [&] {
        ++setup_attempts;
        return true;
    }));
    CHECK(setup_attempts == 1);
    CHECK(conflict == mod_bus::i2cOwner(0x30, 3));
}

TEST_CASE("RAM estimate charges the registered link allowance per node")
{
    const auto &link = mod_aux_link::kAuxLinkType;
    core::Registry registry;
    const core::ModuleType *types[]{&link};
    REQUIRE(registry.init(types).ok());
    std::array<uint32_t, core::defs::link_aux::kDesc.items.size()> link_values{};
    const core::LayoutEntry view[]{
        {&link.desc, link.desc.type_id, 0, 0, "link", link_values.data()},
        {&link.desc, link.desc.type_id, 1, 1, "link2", link_values.data()},
        {&core::defs::bus_spi::kDesc, 0x40, 0, 0, "spi", nullptr},
        {&core::defs::bus_i2c::kDesc, 0x41, 0, 1, "i2c", nullptr},
    };
    const core::CoreConfig config{};
    CHECK(link.ram_bytes >= 6U * 1024U);
    CHECK(core::estimateRam(config, view, &registry) ==
          core::estimateRam(config, view) + 2U * (link.ram_bytes - core::kModuleRamBytes));
}
