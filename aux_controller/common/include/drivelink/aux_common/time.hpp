#pragma once

/// Time in aux common: a free-running u32 microsecond counter the target
/// passes in. It wraps after about 71 minutes; every comparison here goes
/// through these helpers, which are correct across one wrap for spans under
/// about 35 minutes (kMaxSpanUs).
///
/// A `now` slightly older than the time it is compared with (a timer that
/// sampled the clock before an interrupt fed the watchdog with a later one)
/// reads as a negative span: hasElapsed() says "not yet" and sinceUs() gives
/// 0, instead of a span of nearly 71 minutes.

#include <cstdint>

namespace drivelink::aux_common {

using TimeUs = uint32_t;

/// The longest span the helpers measure; a larger difference is a `now`
/// before `since`.
inline constexpr uint32_t kMaxSpanUs = 0x7FFF'FFFFU;

/// Microseconds from `since` to `now`, modulo 2^32.
constexpr uint32_t elapsedUs(TimeUs now, TimeUs since) { return static_cast<uint32_t>(now - since); }

/// Microseconds from `since` to `now`, or 0 if `now` is before `since`.
constexpr uint32_t sinceUs(TimeUs now, TimeUs since)
{
    const uint32_t span = elapsedUs(now, since);
    return span <= kMaxSpanUs ? span : 0U;
}

/// True once `now` is at or past `since + span_us`; never while `now` is
/// before `since`.
constexpr bool hasElapsed(TimeUs now, TimeUs since, uint32_t span_us)
{
    const uint32_t span = elapsedUs(now, since);
    return span <= kMaxSpanUs && span >= span_us;
}

} // namespace drivelink::aux_common
