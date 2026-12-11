#pragma once

#include <cstdint>
#include "driver/gpio.h"
#include "esp_err.h"

namespace servo_hal {

inline constexpr uint32_t kDutyResolutionBits = 14;
inline constexpr uint32_t kMaxDutyTicks = (1U << kDutyResolutionBits) - 1U;
inline constexpr uint16_t kMinFreqHz = 50;
inline constexpr uint16_t kMaxFreqHz = 333;

/// Move-only wrapper for one positional RC PWM servo output on ESP32-S3 LEDC.
///
/// Each Servo takes the low-speed LEDC channel its caller names (0..7 on the
/// ESP32-S3) on the LEDC timer it names (0..3), D-87 and D-70. Servos that
/// name one timer share it at one frequency. All channels use 14-bit
/// resolution (`50..333 Hz`).
///
/// Construction starts the output forced low (LEDC stopped, idle level 0).
/// `writeDuty()` and `stop()` are serialized per channel with a spinlock so
/// the monitor task may call `stop()` concurrently with the owning loop's
/// `writeDuty()` without blocking, allocating, or logging.
///
/// Usage:
///   servo_hal::Servo servo(GPIO_NUM_1, 0, 0, 50); // channel 0, timer 0
///   if (servo.isValid()) {
///       servo.writeDuty(1229); // ~1500 us at 50 Hz, 14-bit
///       servo.stop();          // force idle-low from any task
///   }
class Servo {
public:
    /// Construct a servo output on `pwm_gpio`, LEDC `channel` and `timer`, at
    /// `pwm_freq_hz` (`50..333 Hz`). Starts forced low; call `writeDuty()` to
    /// emit pulses. Setup only: acquires from the mutex-guarded LEDC pool.
    Servo(gpio_num_t pwm_gpio, uint8_t channel, uint8_t timer, uint16_t pwm_freq_hz);

    /// Destructor. Forces the PWM output low, releases the GPIO, and returns
    /// the LEDC channel (and timer when unreferenced) to the pool.
    ~Servo();

    Servo(const Servo &) = delete;
    Servo &operator=(const Servo &) = delete;

    Servo(Servo &&other) noexcept;
    Servo &operator=(Servo &&other) noexcept;

    /// Write a 14-bit duty tick count in `[0, kMaxDutyTicks]` and enable PWM
    /// output (cleanly resumes pulses after `stop()`). Non-blocking,
    /// allocation-free, non-logging; serialized against `stop()` on this
    /// channel via a per-channel spinlock.
    /// @return ESP_OK, ESP_ERR_INVALID_STATE when not valid,
    ///         ESP_ERR_INVALID_ARG when `duty_ticks > kMaxDutyTicks`,
    ///         or the driver error.
    esp_err_t writeDuty(uint32_t duty_ticks);

    /// Force the PWM output idle-low (stop pulses). Idempotent, non-blocking,
    /// allocation-free, non-logging; serialized against `writeDuty()` on this
    /// channel via a per-channel spinlock.
    /// @return ESP_OK, ESP_ERR_INVALID_STATE when not valid, or the driver error.
    esp_err_t stop();

    /// LEDC timer resolution in bits (14).
    static constexpr uint32_t resolutionBits() { return kDutyResolutionBits; }

    /// Returns true if LEDC hardware was allocated successfully.
    bool isValid() const;

    /// Why construction failed: ESP_OK when valid, ESP_ERR_INVALID_ARG for a
    /// bad/in-use GPIO, a channel or timer out of range or an out-of-range
    /// frequency, ESP_ERR_INVALID_STATE when the channel is taken, the timer
    /// runs at another frequency or the object was moved from, otherwise the
    /// driver error.
    esp_err_t initError() const;

private:
    struct Impl;
    Impl *m_impl;
};

} // namespace servo_hal
