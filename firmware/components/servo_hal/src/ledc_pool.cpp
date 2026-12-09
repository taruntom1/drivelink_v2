#include "ledc_pool.hpp"
#include "esp_servo.hpp"
#include "esp_log.h"
#include <cassert>

static const char *const TAG = "ledc_pool";

namespace servo_hal {
namespace detail {

LedcPool::ChannelSlot LedcPool::s_channels[kMaxChannels] = {};
LedcPool::TimerSlot LedcPool::s_timers[kMaxTimers] = {};

SemaphoreHandle_t LedcPool::poolMutex()
{
    // Function-local static: C++ guarantees one-time, thread-safe
    // initialization so concurrent first allocations share one mutex.
    static const SemaphoreHandle_t mutex = [] {
        SemaphoreHandle_t m = xSemaphoreCreateMutex();
        assert(m != nullptr);
        return m;
    }();
    return mutex;
}

void LedcPool::releaseGpio(gpio_num_t pwm_gpio)
{
    if (GPIO_IS_VALID_OUTPUT_GPIO(pwm_gpio)) {
        // Disconnect the LEDC matrix output and revoke IDF's GPIO reservation,
        // then replace gpio_reset_pin's default pull-up with a weak pull-down
        // so an unpowered servo signal line stays low rather than pulled high.
        (void)gpio_reset_pin(pwm_gpio);
        (void)gpio_pullup_dis(pwm_gpio);
        (void)gpio_pulldown_en(pwm_gpio);
    }
}

void LedcPool::releaseTimerLocked(size_t timer_idx)
{
    if (timer_idx >= kMaxTimers || !s_timers[timer_idx].in_use) {
        return;
    }
    if (s_timers[timer_idx].ref_count > 1U) {
        --s_timers[timer_idx].ref_count;
        return;
    }

    const auto timer = static_cast<ledc_timer_t>(timer_idx);
    // ESP-IDF 5.5 requires the timer to be paused before deconfigure = true.
    const esp_err_t pause_err = ledc_timer_pause(kSpeedMode, timer);
    if (pause_err != ESP_OK) {
        ESP_LOGW(TAG, "Failed to pause LEDC timer %u: %s",
                 static_cast<unsigned>(timer_idx), esp_err_to_name(pause_err));
    }

    ledc_timer_config_t deconf{};
    deconf.speed_mode = kSpeedMode;
    deconf.timer_num = timer;
    deconf.deconfigure = true;
    const esp_err_t del_err = ledc_timer_config(&deconf);
    if (del_err != ESP_OK) {
        ESP_LOGW(TAG, "Failed to deconfigure LEDC timer %u: %s",
                 static_cast<unsigned>(timer_idx), esp_err_to_name(del_err));
    }

    s_timers[timer_idx] = {};
}

esp_err_t LedcPool::allocate(gpio_num_t pwm_gpio, uint16_t pwm_freq_hz, LedcChannel &out)
{
    if (!GPIO_IS_VALID_OUTPUT_GPIO(pwm_gpio)) {
        ESP_LOGE(TAG, "Invalid servo GPIO %d (must be output-capable)", static_cast<int>(pwm_gpio));
        return ESP_ERR_INVALID_ARG;
    }
    if (pwm_freq_hz < kMinFreqHz || pwm_freq_hz > kMaxFreqHz) {
        ESP_LOGE(TAG, "Servo PWM frequency %u Hz is out of range (%u..%u Hz)",
                 static_cast<unsigned>(pwm_freq_hz), static_cast<unsigned>(kMinFreqHz),
                 static_cast<unsigned>(kMaxFreqHz));
        return ESP_ERR_INVALID_ARG;
    }

    const SemaphoreHandle_t mtx = poolMutex();
    xSemaphoreTake(mtx, portMAX_DELAY);

    // Reject duplicate GPIO claims across active servo channels.
    for (size_t i = 0; i < kMaxChannels; ++i) {
        if (s_channels[i].in_use && s_channels[i].pwm_gpio == pwm_gpio) {
            xSemaphoreGive(mtx);
            ESP_LOGE(TAG, "GPIO %d is already in use by LEDC channel %u",
                     static_cast<int>(pwm_gpio), static_cast<unsigned>(i));
            return ESP_ERR_INVALID_ARG;
        }
    }

    // 1. Find a free LEDC channel.
    size_t ch_idx = kMaxChannels;
    for (size_t i = 0; i < kMaxChannels; ++i) {
        if (!s_channels[i].in_use) {
            ch_idx = i;
            break;
        }
    }
    if (ch_idx == kMaxChannels) {
        xSemaphoreGive(mtx);
        ESP_LOGE(TAG, "No free LEDC channel (max %u servos)", static_cast<unsigned>(kMaxChannels));
        return ESP_ERR_NOT_FOUND;
    }

    // 2. Reuse an active timer with the same frequency, or configure a free one.
    size_t timer_idx = kMaxTimers;
    bool reused_timer = false;
    for (size_t i = 0; i < kMaxTimers; ++i) {
        if (s_timers[i].in_use && s_timers[i].freq_hz == pwm_freq_hz) {
            timer_idx = i;
            reused_timer = true;
            break;
        }
    }
    if (!reused_timer) {
        for (size_t i = 0; i < kMaxTimers; ++i) {
            if (!s_timers[i].in_use) {
                timer_idx = i;
                break;
            }
        }
    }
    if (timer_idx == kMaxTimers) {
        xSemaphoreGive(mtx);
        ESP_LOGE(TAG, "No free LEDC timer for %u Hz (max %u distinct frequencies)",
                 static_cast<unsigned>(pwm_freq_hz), static_cast<unsigned>(kMaxTimers));
        return ESP_ERR_NOT_FOUND;
    }

    if (reused_timer) {
        ++s_timers[timer_idx].ref_count;
    } else {
        ledc_timer_config_t timer_cfg{};
        timer_cfg.speed_mode = kSpeedMode;
        timer_cfg.duty_resolution = kDutyResolution;
        timer_cfg.timer_num = static_cast<ledc_timer_t>(timer_idx);
        timer_cfg.freq_hz = pwm_freq_hz;
        timer_cfg.clk_cfg = LEDC_AUTO_CLK;
        timer_cfg.deconfigure = false;

        const esp_err_t ret = ledc_timer_config(&timer_cfg);
        if (ret != ESP_OK) {
            xSemaphoreGive(mtx);
            ESP_LOGE(TAG, "Failed to configure LEDC timer %u at %u Hz: %s",
                     static_cast<unsigned>(timer_idx), static_cast<unsigned>(pwm_freq_hz),
                     esp_err_to_name(ret));
            return ret;
        }
        s_timers[timer_idx].in_use = true;
        s_timers[timer_idx].freq_hz = pwm_freq_hz;
        s_timers[timer_idx].ref_count = 1;
    }

    // 3. Configure channel at duty 0, then force output low with ledc_stop().
    const auto channel = static_cast<ledc_channel_t>(ch_idx);
    const auto timer = static_cast<ledc_timer_t>(timer_idx);

    ledc_channel_config_t ch_cfg{};
    ch_cfg.gpio_num = static_cast<int>(pwm_gpio);
    ch_cfg.speed_mode = kSpeedMode;
    ch_cfg.channel = channel;
    ch_cfg.intr_type = LEDC_INTR_DISABLE;
    ch_cfg.timer_sel = timer;
    ch_cfg.duty = 0;
    ch_cfg.hpoint = 0;
    ch_cfg.sleep_mode = LEDC_SLEEP_MODE_NO_ALIVE_NO_PD;
    ch_cfg.flags.output_invert = 0;

    esp_err_t ret = ledc_channel_config(&ch_cfg);
    if (ret != ESP_OK) {
        releaseTimerLocked(timer_idx);
        xSemaphoreGive(mtx);
        ESP_LOGE(TAG, "Failed to configure LEDC channel %u on GPIO %d: %s",
                 static_cast<unsigned>(ch_idx), static_cast<int>(pwm_gpio), esp_err_to_name(ret));
        return ret;
    }

    ret = ledc_stop(kSpeedMode, channel, 0);
    if (ret != ESP_OK) {
        releaseGpio(pwm_gpio);
        releaseTimerLocked(timer_idx);
        xSemaphoreGive(mtx);
        ESP_LOGE(TAG, "Failed to stop LEDC channel %u after setup: %s",
                 static_cast<unsigned>(ch_idx), esp_err_to_name(ret));
        return ret;
    }

    s_channels[ch_idx].in_use = true;
    s_channels[ch_idx].pwm_gpio = pwm_gpio;

    out.pwm_gpio = pwm_gpio;
    out.channel = channel;
    out.timer = timer;
    out.freq_hz = pwm_freq_hz;

    ESP_LOGI(TAG, "Allocated servo: ch=%u timer=%u (refs=%u) gpio=%d %u Hz (14-bit)",
             static_cast<unsigned>(ch_idx), static_cast<unsigned>(timer_idx),
             static_cast<unsigned>(s_timers[timer_idx].ref_count),
             static_cast<int>(pwm_gpio), static_cast<unsigned>(pwm_freq_hz));

    xSemaphoreGive(mtx);
    return ESP_OK;
}

void LedcPool::deallocate(LedcChannel &ch)
{
    const SemaphoreHandle_t mtx = poolMutex();
    xSemaphoreTake(mtx, portMAX_DELAY);

    const auto ch_idx = static_cast<size_t>(ch.channel);
    const auto timer_idx = static_cast<size_t>(ch.timer);
    const gpio_num_t gpio = ch.pwm_gpio;

    if (ch_idx < kMaxChannels && s_channels[ch_idx].in_use) {
        (void)ledc_stop(kSpeedMode, ch.channel, 0);
        releaseGpio(gpio);
        s_channels[ch_idx] = {};
    }
    releaseTimerLocked(timer_idx);
    ch = {};

    ESP_LOGI(TAG, "Deallocated servo: ch=%u timer=%u gpio=%d",
             static_cast<unsigned>(ch_idx), static_cast<unsigned>(timer_idx),
             static_cast<int>(gpio));

    xSemaphoreGive(mtx);
}

} // namespace detail
} // namespace servo_hal
