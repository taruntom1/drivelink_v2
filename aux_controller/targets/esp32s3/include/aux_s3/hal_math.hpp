#pragma once

/// Pure conversions between aux_common's HAL values and the firmware HALs'
/// (motor_hal, servo_hal) the S3 target drives.

#include <cstdint>

#include "drivelink/protocol/aux_link/cyclic.hpp"

namespace aux_s3 {

/// servo_hal's LEDC resolution: 14 bits, a period of 16384 ticks.
inline constexpr uint32_t kServoDutyBits = 14;
inline constexpr uint32_t kServoMaxDutyTicks = (1U << kServoDutyBits) - 1U;

/// A pulse of `pulse_us` at `freq_hz` in LEDC duty ticks, rounded, at most
/// kServoMaxDutyTicks (a pulse as long as the period or longer).
constexpr uint32_t servoDutyTicks(uint16_t pulse_us, uint16_t freq_hz)
{
    const uint64_t scaled = static_cast<uint64_t>(pulse_us) * freq_hz * (uint64_t{1} << kServoDutyBits);
    const uint64_t ticks = (scaled + 500000U) / 1000000U;
    return ticks > kServoMaxDutyTicks ? kServoMaxDutyTicks : static_cast<uint32_t>(ticks);
}

/// aux_common's motor magnitude (0..kDutyFullScale) and DIR level as
/// motor_hal's speed: negative drives DIR high.
constexpr float motorSpeed(uint16_t magnitude, bool reverse)
{
    constexpr auto kFull = static_cast<uint16_t>(drivelink::protocol::aux_link::kDutyFullScale);
    const float m = static_cast<float>(magnitude > kFull ? kFull : magnitude) / static_cast<float>(kFull);
    return reverse ? -m : m;
}

} // namespace aux_s3
