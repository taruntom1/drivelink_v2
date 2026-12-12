#include "ledc_pool.hpp"
#include "esp_servo.hpp"
#include <cassert>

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
    (void)ledc_timer_pause(kSpeedMode, timer);

    ledc_timer_config_t deconf{};
    deconf.speed_mode = kSpeedMode;
    deconf.timer_num = timer;
    deconf.deconfigure = true;
    (void)ledc_timer_config(&deconf);

    s_timers[timer_idx] = {};
}

esp_err_t LedcPool::allocate(gpio_num_t pwm_gpio, uint8_t channel_idx, uint8_t timer_idx, uint16_t pwm_freq_hz,
                            LedcChannel &out)
{
    if (!GPIO_IS_VALID_OUTPUT_GPIO(pwm_gpio)) {
        return ESP_ERR_INVALID_ARG;
    }
    if (pwm_freq_hz < kMinFreqHz || pwm_freq_hz > kMaxFreqHz) {
        return ESP_ERR_INVALID_ARG;
    }
    if (channel_idx >= kMaxChannels || timer_idx >= kMaxTimers) {
        return ESP_ERR_INVALID_ARG;
    }

    const SemaphoreHandle_t mtx = poolMutex();
    xSemaphoreTake(mtx, portMAX_DELAY);

    // Reject duplicate GPIO claims across active servo channels.
    for (size_t i = 0; i < kMaxChannels; ++i) {
        if (s_channels[i].in_use && s_channels[i].pwm_gpio == pwm_gpio) {
            xSemaphoreGive(mtx);
            return ESP_ERR_INVALID_ARG;
        }
    }

    // 1. Find a free LEDC channel.
    const size_t ch_idx = channel_idx;
    if (s_channels[ch_idx].in_use) {
        xSemaphoreGive(mtx);
        return ESP_ERR_INVALID_STATE;
    }

    const bool reused_timer = s_timers[timer_idx].in_use;
    if (reused_timer && s_timers[timer_idx].freq_hz != pwm_freq_hz) {
        xSemaphoreGive(mtx);
        return ESP_ERR_INVALID_STATE;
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
        return ret;
    }

    ret = ledc_stop(kSpeedMode, channel, 0);
    if (ret != ESP_OK) {
        releaseGpio(pwm_gpio);
        releaseTimerLocked(timer_idx);
        xSemaphoreGive(mtx);
        return ret;
    }

    s_channels[ch_idx].in_use = true;
    s_channels[ch_idx].pwm_gpio = pwm_gpio;

    out.pwm_gpio = pwm_gpio;
    out.channel = channel;
    out.timer = timer;
    out.freq_hz = pwm_freq_hz;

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

    xSemaphoreGive(mtx);
}

} // namespace detail
} // namespace servo_hal
