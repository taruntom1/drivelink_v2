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
/// Up to 8 Servo instances may run concurrently (the 8 ESP32-S3 low-speed LEDC
/// channels), sharing up to 4 LEDC timers via reference-counted allocation
/// keyed by `pwm_freq_hz`. All channels use 14-bit resolution (`50..333 Hz`).
///
/// Construction starts the output forced low (LEDC stopped, idle level 0).
/// `writeDuty()` and `stop()` are serialized per channel with a spinlock so
/// the monitor task may call `stop()` concurrently with the owning loop's
/// `writeDuty()` without blocking, allocating, or logging.
///
/// Usage:
///   servo_hal::Servo servo(GPIO_NUM_1, 50);
///   if (servo.isValid()) {
///       servo.writeDuty(1229); // ~1500 us at 50 Hz, 14-bit
///       servo.stop();          // force idle-low from any task
///   }
class Servo {
public:
    /// Construct a servo output on `pwm_gpio` at `pwm_freq_hz` (`50..333 Hz`).
    /// Starts forced low; call `writeDuty()` to emit pulses.
    /// Setup only: acquires from the mutex-guarded LEDC pool.
    Servo(gpio_num_t pwm_gpio, uint16_t pwm_freq_hz);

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
    /// bad/in-use GPIO or out-of-range frequency, ESP_ERR_NOT_FOUND when all
    /// 8 LEDC channels or all 4 frequency timers are in use,
    /// ESP_ERR_INVALID_STATE for a moved-from object, otherwise the driver error.
    esp_err_t initError() const;

private:
    struct Impl;
    Impl *m_impl;
};

} // namespace servo_hal
