#include "mod_imu_bno055/bus.hpp"
#include "core/core_config.hpp"
#include "bus_master/i2c.hpp"
#include "esp_err.h"
#include "drivelink/protocol/gen/type_imu_bno055.hpp"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "mod_bus/i2c_ports.hpp"
#include "tick_util.hpp"
#include <array>
#include <algorithm>

namespace mod_imu_bno055 {
namespace {
class IdfBus final : public Bus {
public:
    explicit IdfBus(const BusConfig &config) : m_config(config) {}
    core_os::Err init(uint8_t instance, uint16_t &conflict) {
        if (!validBusConfig(m_config)) { return ESP_ERR_INVALID_ARG; }
        const auto allowed = core::coreConfigFromKconfig().gpio_allowed_mask;
        if (!(allowed & core::gpio_policy::gpioBit(m_config.sda)) ||
            !(allowed & core::gpio_policy::gpioBit(m_config.scl))) { return ESP_ERR_INVALID_ARG; }
        const uint16_t owner = mod_bus::i2cOwner(core::defs::imu_bno055::kDesc.type_id, instance);
        if (!m_claim.acquire(mod_bus::sharedI2cPorts(), m_config.port, owner, conflict)) {
            return ESP_ERR_NOT_FOUND;
        }
        const auto err = m_master.open(m_config.port, m_config.sda, m_config.scl);
        return err == core_os::kOk ? m_master.add(m_device, m_config.address, m_config.hz) : err;
    }
    ~IdfBus() override { (void)m_master.remove(m_device); }
    core_os::Err read(uint8_t reg, std::span<uint8_t> out) override {
        if (out.empty() || out.size() > 54) { return ESP_ERR_INVALID_ARG; }
        return m_master.transfer(m_device, {&reg, 1}, out, m_config.timeout_ms);
    }
    core_os::Err write(uint8_t reg, std::span<const uint8_t> bytes) override {
        if (bytes.empty() || bytes.size() > 22) { return ESP_ERR_INVALID_ARG; }
        std::array<uint8_t,23> tx{}; tx[0] = reg;
        std::copy(bytes.begin(), bytes.end(), tx.begin()+1);
        return m_master.transfer(m_device, {tx.data(), bytes.size()+1}, {}, m_config.timeout_ms);
    }
    void delayMs(uint32_t ms) override { if (ms) { vTaskDelay(rtos_util::msToTicksCeil(ms)+1); } }
private:
    BusConfig m_config;
    mod_bus::I2cPortClaim m_claim;
    bus_master::I2cMaster m_master;
    bus_master::I2cMaster::Device m_device;
};
}
std::unique_ptr<Bus> openBus(const BusConfig &config, core_os::Err &err, uint8_t instance, uint16_t *conflict) {
    auto bus = std::make_unique<IdfBus>(config);
    uint16_t owner = 0;
    err = bus->init(instance, owner);
    if (conflict) { *conflict = owner; }
    if (err) { return nullptr; }
    return bus;
}
} // namespace mod_imu_bno055
