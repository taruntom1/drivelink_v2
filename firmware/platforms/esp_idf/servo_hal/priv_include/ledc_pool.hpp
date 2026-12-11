#pragma once

#include <cstddef>
#include <cstdint>
#include "driver/gpio.h"
#include "driver/ledc.h"
#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

namespace servo_hal {
namespace detail {

/// One allocated LEDC servo channel bound to a shared frequency timer.
struct LedcChannel {
    gpio_num_t pwm_gpio = GPIO_NUM_NC;
    ledc_channel_t channel = LEDC_CHANNEL_MAX;
    ledc_timer_t timer = LEDC_TIMER_MAX;
    uint16_t freq_hz = 0;
};

/// Static resource pool for ESP32-S3 LEDC channels (8) and timers (4).
///
/// Setup/teardown paths are guarded by a FreeRTOS mutex; never acquired on
/// real-time paths (`writeDuty()` / `stop()`). The layout names each servo's
/// channel and timer (D-87, D-70): a channel is an owned slot, and a timer is
/// shared, reference-counted, by the channels that name it at its frequency.
/// The pool passes both indices to IDF as they are.
class LedcPool {
public:
    static constexpr size_t kMaxChannels = 8;
    static constexpr size_t kMaxTimers = 4;
    static constexpr ledc_mode_t kSpeedMode = LEDC_LOW_SPEED_MODE;
    static constexpr ledc_timer_bit_t kDutyResolution = LEDC_TIMER_14_BIT;

    static_assert(kMaxChannels <= LEDC_CHANNEL_MAX, "ESP32-S3 provides 8 LEDC channels");
    static_assert(kMaxTimers <= LEDC_TIMER_MAX, "ESP32-S3 provides 4 LEDC timers");

    /// Allocate LEDC channel `channel` on 14-bit timer `timer` (configured
    /// now, or shared when it runs at `pwm_freq_hz` already) for `pwm_gpio`
    /// at `pwm_freq_hz` (`50..333 Hz`), leaving the output forced low.
    /// @return ESP_OK on success, ESP_ERR_INVALID_ARG for bad/in-use GPIO, a
    ///         channel or timer out of range or an out-of-range frequency,
    ///         ESP_ERR_INVALID_STATE when the channel is taken or the timer
    ///         runs at another frequency, or the driver error. Partial
    ///         resources are rolled back on failure.
    static esp_err_t allocate(gpio_num_t pwm_gpio, uint8_t channel, uint8_t timer, uint16_t pwm_freq_hz,
                              LedcChannel &out);

    /// Force the channel output low, reset the GPIO to pulled-down idle, free
    /// the channel slot, and decrement/deconfigure the timer when unreferenced.
    static void deallocate(LedcChannel &ch);

private:
    LedcPool() = delete;

    struct ChannelSlot {
        bool in_use = false;
        gpio_num_t pwm_gpio = GPIO_NUM_NC;
    };

    struct TimerSlot {
        bool in_use = false;
        uint16_t freq_hz = 0;
        uint8_t ref_count = 0;
    };

    static ChannelSlot s_channels[kMaxChannels];
    static TimerSlot s_timers[kMaxTimers];

    static SemaphoreHandle_t poolMutex();
    static void releaseGpio(gpio_num_t pwm_gpio);
    static void releaseTimerLocked(size_t timer_idx);
};

} // namespace detail
} // namespace servo_hal
