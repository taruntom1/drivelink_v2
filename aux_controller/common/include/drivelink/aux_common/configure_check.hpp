#pragma once

/// The CONFIGURE dry run (design §5.5, §7): every record of a request is
/// checked against the board before anything changes, and an accepted
/// request resolves into a Plan that names the peripheral unit behind each
/// channel. Nothing here touches hardware.

#include <array>
#include <cstddef>
#include <cstdint>

#include "drivelink/aux_common/board.hpp"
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

/// "No unit" in a Resource (a function without a peripheral, DIR).
inline constexpr uint8_t kNoUnit = 0xFF;

/// The peripheral unit and channel behind one pin of a channel. For an "any"
/// capability, `unit` is the pool unit the dry run picked (0-based) and
/// `freq_slot` the pool frequency it shares (kNoUnit when the pool has no
/// frequency limit); for a fixed one, the table's unit and channel.
struct Resource {
    link::PeripheralKind kind = link::PeripheralKind::Gpio;
    uint8_t unit = kNoUnit;
    uint8_t channel = kNoUnit;
    uint8_t freq_slot = kNoUnit;
    bool from_pool = false;
};

/// One channel of an accepted CONFIGURE: its record and, per pin, the
/// resource behind it (motor: PWM, DIR; encoder: A, B; servo: PWM;
/// closed loop: PWM, DIR, A, B).
struct ResolvedChannel {
    link::ChannelConfig config;
    std::array<Resource, 4> pins{};
};

/// What START applies.
struct Plan {
    uint16_t epoch = 0;
    uint16_t timeout_ms = 0;
    uint8_t count = 0;
    std::array<ResolvedChannel, link::kMaxChannels> channels{};
    link::Layout layout() const;
};

/// Check every record of `request` against `board`, in order. Per record the
/// checks run: channel count, class served, each pin (reserved by the board:
/// PinConflict; not in the table: NoSuchPin; used by an earlier accepted
/// record or twice in this one: PinConflict), an output on an unsafe pin,
/// each pin's function, the hardware limits, then the peripheral (busy, or
/// a frequency its unit or pool can't run; an encoder whose A and B can
/// never share a unit gets PinFunction). Units are picked greedily in
/// record order, each pin's capabilities in table order; a refused record
/// takes no pin or unit. `plan` is complete when the response is accepted
/// and must not be used otherwise. The caller checks configureNodeValid()
/// first.
link::ConfigureResponse checkConfigure(const Board &board, const link::ConfigureRequest &request, Plan &plan);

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
