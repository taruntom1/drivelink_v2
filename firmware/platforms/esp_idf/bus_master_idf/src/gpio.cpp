#include "bus_master/gpio.hpp"

#include "driver/gpio.h"
#include "drivelink/protocol/defs.hpp"

namespace bus_master {

bool validInputPin(uint8_t pin) { return GPIO_IS_VALID_GPIO(pin); }
bool validOutputPin(uint8_t pin) { return GPIO_IS_VALID_OUTPUT_GPIO(pin); }
core_os::Err invalidPinError() { return ESP_ERR_INVALID_ARG; }
core_os::Err unavailablePortError() { return ESP_ERR_NOT_FOUND; }

Boot0::~Boot0() { reset(); }

void Boot0::reset()
{
    if (m_pin != GPIO_NUM_NC) {
        (void)gpio_reset_pin(static_cast<gpio_num_t>(m_pin));
        m_pin = GPIO_NUM_NC;
    }
}

core_os::Err Boot0::holdLow(uint8_t pin)
{
    if (pin == drivelink::protocol::defs::kNoGpio) {
        return ESP_OK;
    }
    if (!validOutputPin(pin)) {
        return ESP_ERR_INVALID_ARG;
    }

    // Load the output latch before enabling the output.
    m_pin = pin;
    esp_err_t err = gpio_set_level(static_cast<gpio_num_t>(pin), 0);
    if (err == ESP_OK) {
        const gpio_config_t config{
            .pin_bit_mask = uint64_t{1} << pin,
            .mode = GPIO_MODE_OUTPUT,
            .pull_up_en = GPIO_PULLUP_DISABLE,
            .pull_down_en = GPIO_PULLDOWN_DISABLE,
            .intr_type = GPIO_INTR_DISABLE,
        };
        err = gpio_config(&config);
    }
    return err;
}

} // namespace bus_master
