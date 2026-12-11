#include "esp_servo.hpp"
#include "ledc_pool.hpp"
#include "driver/ledc.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include <utility>

static const char *const TAG = "esp_servo";

namespace servo_hal {

struct Servo::Impl {
    detail::LedcChannel channel;
    portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
    esp_err_t init_error = ESP_ERR_INVALID_ARG;
    bool valid = false;
};

Servo::Servo(gpio_num_t pwm_gpio, uint8_t channel, uint8_t timer, uint16_t pwm_freq_hz)
    : m_impl(new Impl{})
{
    static_assert(sizeof(Impl) <= 64, "Servo::Impl exceeds expected RAM budget");
    const esp_err_t ret = detail::LedcPool::allocate(pwm_gpio, channel, timer, pwm_freq_hz, m_impl->channel);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Failed to allocate servo on GPIO %d, channel %u, timer %u (%u Hz): %s",
                 static_cast<int>(pwm_gpio), static_cast<unsigned>(channel), static_cast<unsigned>(timer),
                 static_cast<unsigned>(pwm_freq_hz),
                 esp_err_to_name(ret));
        m_impl->init_error = ret;
        return;
    }

    m_impl->init_error = ESP_OK;
    m_impl->valid = true;
}

Servo::~Servo()
{
    if (m_impl) {
        if (m_impl->valid) {
            (void)stop();
            detail::LedcPool::deallocate(m_impl->channel);
        }
        delete m_impl;
        m_impl = nullptr;
    }
}

Servo::Servo(Servo &&other) noexcept
    : m_impl(std::exchange(other.m_impl, nullptr))
{
}

Servo &Servo::operator=(Servo &&other) noexcept
{
    if (this != &other) {
        if (m_impl) {
            if (m_impl->valid) {
                (void)stop();
                detail::LedcPool::deallocate(m_impl->channel);
            }
            delete m_impl;
        }
        m_impl = std::exchange(other.m_impl, nullptr);
    }
    return *this;
}

esp_err_t Servo::writeDuty(uint32_t duty_ticks)
{
    // Validate state and range before entering the critical section so IDF's
    // LEDC checks never hit an error-logging path while interrupts are masked.
    if (!m_impl || !m_impl->valid) {
        return ESP_ERR_INVALID_STATE;
    }
    if (duty_ticks > kMaxDutyTicks) {
        return ESP_ERR_INVALID_ARG;
    }

    const ledc_channel_t ch = m_impl->channel.channel;
    portENTER_CRITICAL(&m_impl->mux);
    // Fade service is never installed, so ledc_set_duty() does pure register
    // writes under IDF's internal spinlock, and ledc_update_duty() sets
    // sig_out_en=true + duty_start + ls_channel_update (cleanly resuming after
    // ledc_stop()). Lock order is always m_impl->mux -> ledc_spinlock.
    esp_err_t ret = ledc_set_duty(detail::LedcPool::kSpeedMode, ch, duty_ticks);
    if (ret == ESP_OK) {
        ret = ledc_update_duty(detail::LedcPool::kSpeedMode, ch);
    }
    portEXIT_CRITICAL(&m_impl->mux);
    return ret;
}

esp_err_t Servo::stop()
{
    if (!m_impl || !m_impl->valid) {
        return ESP_ERR_INVALID_STATE;
    }

    const ledc_channel_t ch = m_impl->channel.channel;
    portENTER_CRITICAL(&m_impl->mux);
    const esp_err_t ret = ledc_stop(detail::LedcPool::kSpeedMode, ch, 0);
    portEXIT_CRITICAL(&m_impl->mux);
    return ret;
}

bool Servo::isValid() const
{
    return m_impl && m_impl->valid;
}

esp_err_t Servo::initError() const
{
    return m_impl ? m_impl->init_error : ESP_ERR_INVALID_STATE;
}

} // namespace servo_hal
