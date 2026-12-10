#pragma once

/// The target HAL: everything aux common needs from the hardware. Each aux
/// target implements it (Phase 6 onward); the native tests use a fake.
///
/// Rules every implementation keeps:
/// - At boot the driver enable is off and every channel pin as at reset.
/// - Calls come from one context at a time. Writes, reads, `setDriverEnable`
///   and `readStraps` never block and never allocate. Opens and closes run
///   where the target allows (a task on ESP-IDF) and may allocate and take an
///   uncontended lock: they happen only at START and when a configuration is
///   dropped, never per exchange.
/// - `*Open` sets the channel up on the resolved resources with its output
///   **off** (PWM low, no servo pulses) and returns false if the hardware
///   refuses; the channel is then never written and gets its fault bit.
/// - `*Close` leaves the pins as at reset: off or high-Z. Only an opened
///   channel is closed.
/// - `motorWrite` writes DIR only together with a nonzero magnitude (the
///   `motor_hal` contract); a zero magnitude only pulls PWM low. Common code
///   keeps the reversal rule, so DIR never changes under a nonzero output.

#include <cstdint>

#include "drivelink/aux_common/configure_check.hpp"

namespace drivelink::aux_common {

class Hal {
public:
    Hal() = default;
    Hal(const Hal &) = delete;
    Hal &operator=(const Hal &) = delete;

    virtual bool motorOpen(uint8_t channel, const ResolvedChannel &resolved) = 0;
    /// `magnitude` is 0..link::kDutyFullScale of full duty; `reverse` the DIR level.
    virtual void motorWrite(uint8_t channel, uint16_t magnitude, bool reverse) = 0;
    virtual void motorClose(uint8_t channel) = 0;

    virtual bool encoderOpen(uint8_t channel, const ResolvedChannel &resolved) = 0;
    virtual int32_t encoderRead(uint8_t channel) = 0;
    /// A current sample for feedback control. Targets that can detect a
    /// failed read return false, so the closed-loop motor stops immediately.
    virtual bool encoderSample(uint8_t channel, int32_t &count)
    {
        count = encoderRead(channel);
        return true;
    }
    virtual void encoderClose(uint8_t channel) = 0;

    virtual bool servoOpen(uint8_t channel, const ResolvedChannel &resolved) = 0;
    /// The pulse width in µs; 0 stops the pulses.
    virtual void servoWrite(uint8_t channel, uint16_t pulse_us) = 0;
    virtual void servoClose(uint8_t channel) = 0;

    /// The motor drivers' enable output (a board without one ignores it).
    virtual void setDriverEnable(bool on) = 0;

    /// The address straps' levels, bit i for strap i (read once at boot).
    virtual uint8_t readStraps() = 0;

protected:
    ~Hal() = default;
};

} // namespace drivelink::aux_common
