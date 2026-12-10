#include "doctest.h"

#include <array>
#include <vector>

#include "bus_master/spi_transfer.hpp"
#include "core/ram_estimate.hpp"
#include "core/registry.hpp"
#include "drivelink/protocol/gen/type_bus_i2c.hpp"
#include "drivelink/protocol/gen/type_bus_spi.hpp"
#include "drivelink/protocol/gen/type_link_aux.hpp"
#include "hardware_bus_logic.hpp"
#include "i2c_recovery.hpp"
#include "mod_aux_link/module.hpp"
#include "mod_bus/i2c_ports.hpp"
#include "mod_imu_bno055/bus.hpp"

namespace {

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
    const mod_imu_bno055::BusConfig config{.port = 1, .sda = 4, .scl = 5};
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
