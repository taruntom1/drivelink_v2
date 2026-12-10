// The NRST line on ESP-IDF: an open-drain GPIO, released (high) at start.

#include "mod_aux_link/reset_line.hpp"

#include "driver/gpio.h"
#include "esp_err.h"
#include "esp_log.h"

namespace mod_aux_link::hw {
namespace {

constexpr const char *kTag = "aux_link";

class IdfResetLine final : public ResetLine {
public:
    explicit IdfResetLine(gpio_num_t pin) : m_pin(pin) {}
    ~IdfResetLine() override { (void)gpio_reset_pin(m_pin); }

    IdfResetLine(const IdfResetLine &) = delete;
    IdfResetLine &operator=(const IdfResetLine &) = delete;

    core_os::Err hold(bool in_reset) override { return gpio_set_level(m_pin, in_reset ? 0U : 1U); }

private:
    gpio_num_t m_pin;
};

} // namespace

std::unique_ptr<ResetLine> openResetLine(uint8_t pin, core_os::Err &err)
{
    const auto gpio = static_cast<gpio_num_t>(pin);
    if (!GPIO_IS_VALID_OUTPUT_GPIO(gpio)) {
        err = ESP_ERR_INVALID_ARG;
        return nullptr;
    }
    // Released before it becomes an output: the line never glitches low.
    esp_err_t ret = gpio_set_level(gpio, 1U);
    if (ret == ESP_OK) {
        gpio_config_t config = {};
        config.pin_bit_mask = 1ULL << pin;
        config.mode = GPIO_MODE_OUTPUT_OD;
        config.pull_up_en = GPIO_PULLUP_DISABLE;
        config.pull_down_en = GPIO_PULLDOWN_DISABLE;
        config.intr_type = GPIO_INTR_DISABLE;
        ret = gpio_config(&config);
    }
    if (ret != ESP_OK) {
        ESP_LOGE(kTag, "NRST GPIO %u setup failed: %s", static_cast<unsigned>(pin), esp_err_to_name(ret));
        (void)gpio_reset_pin(gpio);
        err = ret;
        return nullptr;
    }
    err = ESP_OK;
    return std::make_unique<IdfResetLine>(gpio);
}

} // namespace mod_aux_link::hw
