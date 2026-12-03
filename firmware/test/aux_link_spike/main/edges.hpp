#pragma once

// Timestamps of GPIO edges taken in an ISR (esp_timer µs), kept in a ring so
// the k-th edge can be matched with the k-th exchange.

#include <atomic>
#include <cstdint>

#include "driver/gpio.h"
#include "esp_attr.h"
#include "esp_err.h"
#include "esp_timer.h"

namespace spike {

class EdgeLog {
public:
    static constexpr uint32_t kSize = 64;

    void reset() { m_count.store(0, std::memory_order_relaxed); }

    void IRAM_ATTR push(int64_t t)
    {
        const uint32_t i = m_count.load(std::memory_order_relaxed);
        m_t[i % kSize] = t;
        m_count.store(i + 1U, std::memory_order_release);
    }

    uint32_t count() const { return m_count.load(std::memory_order_acquire); }

    /// The time of edge `index`, if it happened and is still in the ring.
    bool get(uint32_t index, int64_t &out) const
    {
        const uint32_t c = count();
        if (index >= c || c - index > kSize) {
            return false;
        }
        out = m_t[index % kSize];
        return true;
    }

    /// The latest edge, if any.
    bool last(int64_t &out) const
    {
        const uint32_t c = count();
        if (c == 0) {
            return false;
        }
        out = m_t[(c - 1U) % kSize];
        return true;
    }

    /// The latest edge at or before `t` still in the ring, with its index.
    bool latestBefore(int64_t t, int64_t &out, uint32_t &index) const
    {
        const uint32_t c = count();
        const uint32_t oldest = c > kSize ? c - kSize : 0U;
        for (uint32_t i = c; i > oldest; --i) {
            const int64_t v = m_t[(i - 1U) % kSize];
            if (v <= t) {
                out = v;
                index = i - 1U;
                return true;
            }
        }
        return false;
    }

    /// Attach to `pin` for edges of `type` (the ISR service must be installed).
    esp_err_t attach(gpio_num_t pin, gpio_int_type_t type)
    {
        m_pin = pin;
        esp_err_t err = gpio_input_enable(pin);
        if (err == ESP_OK) {
            err = gpio_set_intr_type(pin, type);
        }
        if (err == ESP_OK) {
            err = gpio_isr_handler_add(pin, &EdgeLog::isr, this);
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

private:
    static void IRAM_ATTR isr(void *arg) { static_cast<EdgeLog *>(arg)->push(esp_timer_get_time()); }

    std::atomic<uint32_t> m_count{0};
    int64_t m_t[kSize] = {};
    gpio_num_t m_pin = GPIO_NUM_NC;
};

} // namespace spike
