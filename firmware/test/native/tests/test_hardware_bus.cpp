#include "doctest.h"

#include "core/ram_estimate.hpp"
#include "core/registry.hpp"
#include "drivelink/protocol/gen/type_bus_i2c.hpp"
#include "drivelink/protocol/gen/type_bus_spi.hpp"
#include "drivelink/protocol/gen/type_link_aux.hpp"
#include "hardware_bus_logic.hpp"
#include "mod_aux_link/module.hpp"
#include "mod_bus/i2c_ports.hpp"
#include "mod_imu_bno055/bus.hpp"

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

TEST_CASE("I2C recovery evaluates each attached node and rebuilds only once")
{
    mod_bus::RecoveryReplies recovery;
    mod_bus::RecoveryReplies::Addresses nodes;
    nodes.set(0x08);
    nodes.set(0x77);
    recovery.begin(nodes);
    const uint32_t first = recovery.round();
    recovery.observed(first, 0x08, false);
    recovery.observed(first, 0x08, false);
    recovery.observed(first, 0x09, false);
    CHECK_FALSE(recovery.takeRebuild());
    recovery.observed(first, 0x77, true);
    recovery.observed(first, 0x77, false);
    CHECK_FALSE(recovery.takeRebuild());

    recovery.begin(nodes);
    recovery.observed(first, 0x77, true); // buffered reply predates the bus clear
    const uint32_t second = recovery.round();
    recovery.observed(second, 0x08, false);
    CHECK_FALSE(recovery.takeRebuild()); // 0x77 has not supplied a frame
    recovery.observed(second, 0x77, false);
    CHECK(recovery.takeRebuild());
    CHECK_FALSE(recovery.takeRebuild());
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

TEST_CASE("RAM estimate charges the registered link allowance")
{
    const auto &link = mod_aux_link::kAuxLinkType;
    core::Registry registry;
    const core::ModuleType *types[]{&link};
    REQUIRE(registry.init(types).ok());
    std::array<uint32_t, core::defs::link_aux::kDesc.items.size()> link_values{};
    const core::LayoutEntry view[]{
        {&link.desc, link.desc.type_id, 0, 0, "link", link_values.data()},
        {&core::defs::bus_spi::kDesc, 0x40, 0, 0, "spi", nullptr},
        {&core::defs::bus_i2c::kDesc, 0x41, 0, 1, "i2c", nullptr},
    };
    const core::CoreConfig config{};
    CHECK(link.ram_bytes >= 6U * 1024U);
    CHECK(core::estimateRam(config, view, &registry) ==
          core::estimateRam(config, view) + link.ram_bytes - core::kModuleRamBytes);
}
