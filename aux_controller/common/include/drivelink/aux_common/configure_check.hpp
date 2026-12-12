#pragma once

/// The CONFIGURE dry run (design §5.5, §7): every record of a request is
/// checked against the board before anything changes, and an accepted
/// request resolves into a Plan that names the peripheral unit behind each
/// channel. Nothing here touches hardware.

#include <array>
#include <cstddef>
#include <cstdint>

#include "drivelink/aux_common/board.hpp"
#include "drivelink/hwcaps/checker.hpp"
#include "drivelink/protocol/aux_link/channels.hpp"
#include "drivelink/protocol/aux_link/session.hpp"

namespace drivelink::aux_common {

/// The largest watchdog timeout CONFIGURE may carry (design §6.1).
inline constexpr uint16_t kMaxTimeoutMs = 1000;

/// The node part of a CONFIGURE body: the timeout is 1..kMaxTimeoutMs. A
/// request that fails it is refused whole (REJECTED, malformed), not per
/// channel.
constexpr bool configureNodeValid(const link::ConfigureRequest &request)
{
    return request.timeout_ms >= 1U && request.timeout_ms <= kMaxTimeoutMs;
}

/// One channel of an accepted CONFIGURE: its record and, per pin, the
/// resource behind it (motor: PWM, DIR; encoder: A, B; servo: PWM;
/// closed loop: PWM, DIR, A, B).
struct ResolvedChannel {
    link::ChannelConfig config;
    std::array<hwcaps::ResolvedPin, 4> pins{};
};

/// What START applies.
struct Plan {
    uint16_t epoch = 0;
    uint16_t timeout_ms = 0;
    uint8_t count = 0;
    std::array<ResolvedChannel, link::kMaxChannels> channels{};
    link::Layout layout() const;
};

/// Check each record with explicit units. A refused record reserves nothing.
link::ConfigureResponse checkConfigure(const Board &board, const link::ConfigureRequest &request, Plan &plan,
                                        hwcaps::LayoutChecker &checker);

/// The longest cyclic frames this aux handles (HELLO's max_command_bytes and
/// max_state_bytes). Each is at least the empty frame (13 bytes).
struct FrameLimits {
    size_t command_bytes = link::kMaxCommandFrameBytes;
    size_t state_bytes = link::kMaxStateFrameBytes;
};

/// True if both limits are within [empty frame, the link's longest frame].
constexpr bool frameLimitsValid(const FrameLimits &limits)
{
    return limits.command_bytes >= link::kEmptyCyclicFrameBytes &&
           limits.command_bytes <= link::kMaxCommandFrameBytes &&
           limits.state_bytes >= link::kEmptyCyclicFrameBytes && limits.state_bytes <= link::kMaxStateFrameBytes;
}

/// Hold `response` (from checkConfigure) to `limits`: from the first channel
/// whose fields make either cyclic frame longer than its limit, every channel
/// still Ok becomes TooManyChannels, so the request is not accepted.
void checkFrameLimits(const link::ConfigureRequest &request, const FrameLimits &limits,
                      link::ConfigureResponse &response);

} // namespace drivelink::aux_common
