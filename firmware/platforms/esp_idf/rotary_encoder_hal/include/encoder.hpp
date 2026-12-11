#pragma once

#include <cstdint>
#include "driver/gpio.h"
#include "esp_err.h"

namespace rotary_encoder_hal {

namespace detail {
struct PcntUnit;
struct EncoderImpl;
}

/// Quadrature rotary encoder reader using the ESP32-S3 PCNT peripheral.
///
/// Each Encoder instance takes the PCNT unit its caller names (both
/// channels; 0..3 on the ESP32-S3, D-87), configured for 4x quadrature
/// decoding.
///
/// It only counts: the velocity estimate is the caller's (mod_motor's
/// velocity_estimator::VelocityEstimator, from counts sampled at the loop rate).
///
/// Usage:
///   rotary_encoder_hal::Encoder wheel(0, GPIO_NUM_4, GPIO_NUM_5, 1000);
///   int32_t pos = 0;
///   if (wheel.isValid() && wheel.readCount(pos) == ESP_OK) { ... }
///
class Encoder {
public:
    /// Construct an encoder on the given quadrature signal pins.
    /// Allocates a PCNT unit, configures channels for quadrature decoding,
    /// and applies the glitch filter.
    /// @param unit       PCNT unit, 0..3; refused when another encoder has it
    /// @param pin_a      GPIO number for encoder channel A (CLK)
    /// @param pin_b      GPIO number for encoder channel B (DT)
    /// @param glitch_ns  Pulses shorter than this are ignored; 0 turns the
    ///                   filter off. One step is an APB clock cycle (12.5 ns
    ///                   at 80 MHz), the shortest filter; a width above 1023
    ///                   steps fails with ESP_ERR_INVALID_ARG.
    Encoder(uint8_t unit, gpio_num_t pin_a, gpio_num_t pin_b, uint32_t glitch_ns);

    struct Options {
        /// Internal pull-ups on A and B. The PCNT driver enables them; false
        /// disables them again (push-pull encoders, external pull-ups).
        bool pullup = true;
    };
    Encoder(uint8_t unit, gpio_num_t pin_a, gpio_num_t pin_b, uint32_t glitch_ns, const Options &options);

    /// Destructor. Releases the PCNT unit back to the pool.
    ~Encoder();

    Encoder(const Encoder &) = delete;
    Encoder &operator=(const Encoder &) = delete;

    Encoder(Encoder &&other) noexcept;
    Encoder &operator=(Encoder &&other) noexcept;

    /// Read the accumulated count (the PCNT accumulator, so not limited to
    /// 16 bits), reporting the driver result. ISR-safe driver call under the
    /// unit's spinlock; no allocation, no log.
    /// @return ESP_OK, ESP_ERR_INVALID_STATE when not valid, or the driver error.
    esp_err_t readCount(int32_t &count) const;

    /// Returns true if the PCNT hardware was allocated and configured successfully.
    bool isValid() const;

    /// Why construction failed: ESP_OK when valid, ESP_ERR_INVALID_ARG for
    /// bad pins or a unit out of range, ESP_ERR_INVALID_STATE when the unit is
    /// taken, otherwise the driver error. ESP_ERR_INVALID_STATE for a moved-from object.
    esp_err_t initError() const;

private:
    detail::EncoderImpl *m_impl;
};

} // namespace rotary_encoder_hal
