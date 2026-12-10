#include "bus_master/i2c.hpp"

#include "core_os/clock.hpp"
#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "esp_rom_sys.h"
#include "tick_util.hpp"

namespace bus_master {
namespace {

struct GpioLines {
    gpio_num_t sda;
    gpio_num_t scl;
    esp_err_t error = ESP_OK;

    void setSda(bool released) { set(sda, released); }
    void setScl(bool released) { set(scl, released); }
    bool sdaHigh() const { return gpio_get_level(sda) != 0; }
    bool sclHigh() const { return gpio_get_level(scl) != 0; }
    void delayUs(uint32_t us) const { esp_rom_delay_us(us); }

    void set(gpio_num_t pin, bool released)
    {
        const esp_err_t err = gpio_set_level(pin, released ? 1U : 0U);
        if (error == ESP_OK) {
            error = err;
        }
    }
};

} // namespace

I2cFailure i2cFailure(core_os::Err err)
{
    // IDF 5.5.2 also maps NACK, timeout and arbitration loss during a
    // synchronous transfer to INVALID_STATE when its event isn't DONE.
    if (err == ESP_ERR_INVALID_STATE || err == ESP_ERR_INVALID_RESPONSE) {
        return I2cFailure::Aborted;
    }
    return err == ESP_ERR_TIMEOUT ? I2cFailure::Timeout : I2cFailure::Driver;
}

I2cMaster::~I2cMaster()
{
    (void)close();
    if (m_gpio_clear_mode) {
        (void)gpio_reset_pin(static_cast<gpio_num_t>(m_sda));
        (void)gpio_reset_pin(static_cast<gpio_num_t>(m_scl));
    }
}

core_os::Err I2cMaster::open(uint8_t port, uint8_t sda, uint8_t scl)
{
    i2c_master_bus_config_t config{};
    config.i2c_port = port;
    config.sda_io_num = static_cast<gpio_num_t>(sda);
    config.scl_io_num = static_cast<gpio_num_t>(scl);
    config.clk_source = I2C_CLK_SRC_DEFAULT;
    config.glitch_ignore_cnt = 7;
    config.flags.enable_internal_pullup = true;
    i2c_master_bus_handle_t bus = nullptr;
    const esp_err_t err = i2c_new_master_bus(&config, &bus);
    if (err == ESP_OK) {
        m_handle = bus;
        m_sda = sda;
        m_scl = scl;
        m_gpio_clear_mode = false;
    }
    return err;
}

core_os::Err I2cMaster::close()
{
    if (!m_handle) {
        return ESP_OK;
    }
    const esp_err_t err = i2c_del_master_bus(static_cast<i2c_master_bus_handle_t>(m_handle));
    if (err == ESP_OK) {
        m_handle = nullptr;
    }
    return err;
}

core_os::Err I2cMaster::add(Device &device, uint8_t address, uint32_t hz)
{
    i2c_device_config_t config{};
    config.dev_addr_length = I2C_ADDR_BIT_LEN_7;
    config.device_address = address;
    config.scl_speed_hz = hz;
    i2c_master_dev_handle_t handle = nullptr;
    const esp_err_t err = i2c_master_bus_add_device(static_cast<i2c_master_bus_handle_t>(m_handle),
                                                    &config, &handle);
    if (err == ESP_OK) {
        device.m_handle = handle;
    }
    return err;
}

core_os::Err I2cMaster::remove(Device &device)
{
    if (!device.ready()) {
        return ESP_OK;
    }
    const esp_err_t err = i2c_master_bus_rm_device(static_cast<i2c_master_dev_handle_t>(device.m_handle));
    if (err == ESP_OK) {
        device.m_handle = nullptr;
    }
    return err;
}

core_os::Err I2cMaster::transfer(const Device &device, std::span<const uint8_t> tx,
                                std::span<uint8_t> rx, uint16_t timeout_ms, int64_t *called_at_us)
{
    // IDF truncates to ticks and a wait can complete one tick early.
    const int wait_ms = static_cast<int>((rtos_util::msToTicksCeil(timeout_ms) + 1U) * portTICK_PERIOD_MS);
    const auto handle = static_cast<i2c_master_dev_handle_t>(device.m_handle);
    if (called_at_us) {
        *called_at_us = core_os::nowUs();
    }
    if (rx.empty()) {
        return i2c_master_transmit(handle, tx.data(), tx.size(), wait_ms);
    }
    return i2c_master_transmit_receive(handle, tx.data(), tx.size(), rx.data(), rx.size(), wait_ms);
}

uint8_t I2cMaster::lowLines() const
{
    const bool sda = gpio_get_level(static_cast<gpio_num_t>(m_sda)) == 0;
    const bool scl = gpio_get_level(static_cast<gpio_num_t>(m_scl)) == 0;
    return static_cast<uint8_t>((sda ? kSdaLow : 0U) | (scl ? kSclLow : 0U));
}

I2cClearResult I2cMaster::clearLines()
{
    GpioLines pins{static_cast<gpio_num_t>(m_sda), static_cast<gpio_num_t>(m_scl)};
    // Prime both latches to released before enabling open-drain output.
    pins.setSda(true);
    pins.setScl(true);
    if (pins.error != ESP_OK) {
        return {pins.error, lowLines()};
    }
    const gpio_config_t config{
        .pin_bit_mask = (uint64_t{1} << m_sda) | (uint64_t{1} << m_scl),
        .mode = GPIO_MODE_INPUT_OUTPUT_OD,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    m_gpio_clear_mode = true;
    const esp_err_t err = gpio_config(&config);
    if (err != ESP_OK) {
        return {err, lowLines()};
    }
    const bool clear = clockI2cClear(pins);
    return {pins.error != ESP_OK ? pins.error : (clear ? ESP_OK : ESP_ERR_TIMEOUT), lowLines()};
}

} // namespace bus_master
