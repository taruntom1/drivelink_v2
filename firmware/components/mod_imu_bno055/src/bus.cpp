#include "mod_imu_bno055/bus.hpp"

#include "drivelink/hwcaps/mcu.hpp"

namespace mod_imu_bno055 {

namespace hw = drivelink::hwcaps;

namespace {

bool portServes(const hw::Mcu &mcu, uint8_t port, uint8_t sda, uint8_t scl)
{
    if (mcu.gpio_matrix) {
        const hw::PeripheralPool *pool = hw::findPool(mcu, hw::PeripheralKind::I2c);
        return pool != nullptr && port >= pool->first_unit && port - pool->first_unit < pool->unit_count;
    }
    const hw::PinDesc *sda_pin = hw::findPin(mcu, sda);
    const hw::PinDesc *scl_pin = hw::findPin(mcu, scl);
    return sda_pin != nullptr && scl_pin != nullptr &&
           hw::findAltFunc(*sda_pin, hw::PinFunction::I2cSda, port, hw::PeripheralKind::I2c) != nullptr &&
           hw::findAltFunc(*scl_pin, hw::PinFunction::I2cScl, port, hw::PeripheralKind::I2c) != nullptr;
}

} // namespace

bool validBusConfig(const BusConfig &c, const hw::Board &board)
{
    return validTiming(c) && board.mcu != nullptr && c.sda != c.scl && hw::isModulePinAllowed(board, c.sda) &&
           hw::isModulePinAllowed(board, c.scl) && portServes(*board.mcu, c.port, c.sda, c.scl);
}

} // namespace mod_imu_bno055
