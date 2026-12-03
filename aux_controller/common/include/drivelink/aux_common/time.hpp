#pragma once

/// Time in aux common: a free-running u32 microsecond counter the target
/// passes in. It wraps after about 71 minutes; every comparison here goes
/// through these helpers, which are correct across one wrap for spans under
/// about 35 minutes.

#include <cstdint>

namespace drivelink::aux_common {

using TimeUs = uint32_t;

/// Microseconds from `since` to `now`.
constexpr uint32_t elapsedUs(TimeUs now, TimeUs since) { return static_cast<uint32_t>(now - since); }

/// True once `now` is at or past `since + span_us`.
constexpr bool hasElapsed(TimeUs now, TimeUs since, uint32_t span_us) { return elapsedUs(now, since) >= span_us; }

} // namespace drivelink::aux_common
