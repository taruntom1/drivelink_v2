#pragma once

// Pieces both I2C slaves (driver v2 in i2c_test.cpp, register level in
// i2c_ll_slave.cpp) and the master share.

#include <atomic>
#include <cstdint>

#include "driver/gpio.h"
#include "esp_attr.h"
#include "esp_err.h"
#include "esp_rom_gpio.h"
#include "esp_timer.h"
#include "soc/gpio_sig_map.h"

#include "edges.hpp"

namespace spike {

constexpr uint32_t kIdleUsDefault = 500; // SDA quiet this long before a falling edge = a new START

/// SDA falling edges with an idle filter: `starts` keeps the first fall after
/// at least `idle_us` without one (a START after an idle bus; repeated starts
/// and data bits fall inside a transfer and don't count).
class StartLog {
public:
    void reset()
    {
        m_last = 0;
        m_falls.store(0, std::memory_order_relaxed);
        starts.reset();
    }

    void IRAM_ATTR onFall(int64_t t)
    {
        if (m_last == 0 || t - m_last > idle_us) {
            starts.push(t);
        }
        m_last = t;
        m_falls.fetch_add(1, std::memory_order_relaxed);
    }

    uint32_t falls() const { return m_falls.load(std::memory_order_relaxed); }

    esp_err_t attach(gpio_num_t pin)
    {
        m_pin = pin;
        esp_err_t err = gpio_input_enable(pin);
        if (err == ESP_OK) {
            err = gpio_set_intr_type(pin, GPIO_INTR_NEGEDGE);
        }
        if (err == ESP_OK) {
            err = gpio_isr_handler_add(pin, &StartLog::isr, this);
        }
        if (err == ESP_OK) {
            err = gpio_intr_enable(pin);
        }
        return err;
    }

    void detach()
    {
        if (m_pin != GPIO_NUM_NC) {
            gpio_intr_disable(m_pin);
            gpio_isr_handler_remove(m_pin);
            m_pin = GPIO_NUM_NC;
        }
    }

    EdgeLog starts;
    int64_t idle_us = kIdleUsDefault;

private:
    static void IRAM_ATTR isr(void *arg) { static_cast<StartLog *>(arg)->onFall(esp_timer_get_time()); }

    int64_t m_last = 0;
    std::atomic<uint32_t> m_falls{0};
    gpio_num_t m_pin = GPIO_NUM_NC;
};

/// Drive a pad low (open drain) or give it back to `sig`.
inline void holdLow(gpio_num_t pad, uint32_t sig, bool hold)
{
    if (hold) {
        esp_rom_gpio_connect_out_signal(pad, SIG_GPIO_OUT_IDX, false, false);
        gpio_set_level(pad, 0);
    } else {
        gpio_set_level(pad, 1);
        esp_rom_gpio_connect_out_signal(pad, sig, false, false);
    }
}

} // namespace spike
