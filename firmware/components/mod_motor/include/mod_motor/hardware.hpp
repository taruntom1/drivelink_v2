#pragma once

#include "core_os/types.hpp"
#include <cstdint>
#include <memory>

/// The driver seam of the real motor modules. The module logic
/// (`actuator.pwm_dir`, `feedback.quadrature`) is pure; the device backend
/// (`module_adapters_idf/src/motor_hw_idf.cpp`) implements these over motor_hal and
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
    /// Called by the logic once per tick from the loop, before the tick's
    /// write, for a backend that has loop-side work of its own (the aux
    /// backend's ConfigRejected). Bounded, no lock wait. A no-op by default.
    virtual void poll() {}
};

/// One read of a quadrature counter.
struct QuadratureSample {
    int32_t count = 0;   ///< the accumulated count
    int64_t time_us = 0; ///< when it was sampled (core_os::nowUs() time base)
    bool fresh = true;   ///< false: no new sample since the previous read
    /// The counter restarted (an aux reset or a new configuration): `count`
    /// continues the previous one but the time between them is not an
    /// interval, so the logic re-primes on this sample: its new base, and
    /// the velocity from 0. Only with `fresh`.
    bool restart = false;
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
    /// As PwmDirOutput::poll(): once per tick from the loop, before read().
    virtual void poll() {}
};

/// Setup time only (they allocate). `unit` is the PWM or counter unit the
/// layout names (D-87): the backend takes that unit and no other, so it never
/// picks one. On failure: nullptr, and `err` is the driver error (on the
/// device an esp_err_t: ESP_ERR_INVALID_STATE when the unit is taken,
/// ESP_ERR_INVALID_ARG when the MCU has no such unit). `glitch_ns` 0 turns the
/// filter off.
std::unique_ptr<PwmDirOutput> openPwmDir(uint8_t unit, uint8_t pwm_pin, uint8_t dir_pin, uint32_t pwm_freq_hz,
                                         core_os::Err &err);
std::unique_ptr<QuadratureCounter> openQuadrature(uint8_t unit, uint8_t pin_a, uint8_t pin_b, bool pullup,
                                                  uint16_t glitch_ns, core_os::Err &err);

} // namespace mod_motor::hw
