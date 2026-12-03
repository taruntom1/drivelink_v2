#pragma once

#include "core_os/types.hpp"
#include <cstdint>
#include <memory>

/// The driver seam of the real motor modules. The module logic
/// (`actuator.pwm_dir`, `feedback.quadrature`) is pure; the device backend
/// (`src/idf/motor_hw_idf.cpp`) implements these over motor_hal and
/// rotary_encoder_hal, and the native tests link a fake. Nothing here logs.
namespace mod_motor::hw {

/// One PWM+DIR motor output. It is created forced low on an MCPWM operator and
/// timer of its own, so a force or release never touches another output's
/// register and outputs may run at different PWM frequencies.
/// Its destructor forces the PWM output low and frees the channel, which
/// disconnects the pin (it then floats; DIR stays driven).
class PwmDirOutput {
public:
    virtual ~PwmDirOutput() = default;
    /// Signed duty in [-1, 1]: the DIR level (high for negative; left as it
    /// is for zero), then the compare value, which takes effect at the next
    /// PWM period. Loop only.
    virtual core_os::Err write(float duty) = 0;
    /// Force the PWM output low until releaseForce(). Lock-free and
    /// allocation-free; may run on the monitor concurrently with write().
    virtual core_os::Err forceLow() = 0;
    virtual core_os::Err releaseForce() = 0;
};

/// One read of a quadrature counter.
struct QuadratureSample {
    int32_t count = 0;   ///< the accumulated count
    int64_t time_us = 0; ///< when it was sampled (core_os::nowUs() time base)
    bool fresh = true;   ///< false: no new sample since the previous read
};

/// Where a counter's dt comes from.
enum class SampleTiming : uint8_t {
    /// Sampled at each read, at the tick's start: dt is the tick's nominal
    /// dt_s (period × elapsed ticks). The local PCNT counter.
    Nominal,
    /// Samples carry their own times (an aux, sampled at its own exchange):
    /// dt is the time between fresh samples.
    Measured,
};

/// One quadrature encoder counter (4x decoding, accumulated past 16 bits).
class QuadratureCounter {
public:
    virtual ~QuadratureCounter() = default;
    /// Read the latest sample. The caller passes `sample` with `time_us` set
    /// to the tick's start and `fresh` true; a counter sampled at the read
    /// sets only `count`, and one with its own sample times also sets
    /// `time_us`, and `fresh` false when nothing new arrived (`count` is
    /// then ignored). Loop only; bounded, no lock wait, no log.
    virtual core_os::Err read(QuadratureSample &sample) = 0;
    /// Fixed for the counter's life.
    virtual SampleTiming timing() const { return SampleTiming::Nominal; }
};

/// Setup time only (they allocate). On failure: nullptr, and `err` is the
/// driver error (on the device an esp_err_t; ESP_ERR_NOT_FOUND when the
/// MCPWM operators or PCNT units are used up). `glitch_ns` 0 turns the filter
/// off.
std::unique_ptr<PwmDirOutput> openPwmDir(uint8_t pwm_pin, uint8_t dir_pin, uint32_t pwm_freq_hz,
                                         core_os::Err &err);
std::unique_ptr<QuadratureCounter> openQuadrature(uint8_t pin_a, uint8_t pin_b, bool pullup, uint16_t glitch_ns,
                                                  core_os::Err &err);

} // namespace mod_motor::hw
