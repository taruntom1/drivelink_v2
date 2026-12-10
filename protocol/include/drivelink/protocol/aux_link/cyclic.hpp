#pragma once

/// The cyclic images (docs/protocol/aux-link.md): one command frame from
/// DriveLink and one state frame from the aux per cyclic exchange, laid out
/// by the agreed channel list.
///
/// - Command payload: arm_gen u16 | flags u8 | force_mask u16 | epoch u16,
///   then per channel: motor duty i16; encoder nothing; servo output_us u16,
///   fallback_us u16; closed loop mode, setpoint and command counter.
/// - State payload: session_id u16 | epoch u16 | status u8 | fault_mask u16,
///   then per channel: encoder count i32, sample_offset_us u32; motor and
///   servo nothing; closed loop basic or full telemetry.
/// - The empty image (no channels) carries epoch 0, and only it does. Each
///   side decodes with its own layout and, failing that, as the empty image.
///   What a side does on an empty image is a one-time transition of its
///   session (see the spec), never a reaction to every empty frame.

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>

#include "drivelink/protocol/aux_link/channels.hpp"
#include "drivelink/protocol/aux_link/frame.hpp"

namespace drivelink::protocol::aux_link {

/// Command flags. Reserved bits must be 0.
namespace command_flag {
/// A mailbox exchange runs with the **next** cyclic exchange (one tick ahead;
/// on SPI and I2C in the same bus transfer), so the aux has a whole tick to
/// prepare that mailbox reply.
inline constexpr uint8_t kMailboxFollows = 0x01;
/// DriveLink has a new session (it booted): the aux resets its mailbox
/// streams on every command with this bit. DriveLink clears it once a reply's
/// SEQ echoes a command that carried it.
inline constexpr uint8_t kNewSession = 0x02;
inline constexpr uint8_t kKnown = 0x03;
} // namespace command_flag

/// State status bits. Reserved bits must be 0.
namespace status_flag {
/// The aux watchdog tripped. Latched: it stays set, and every motor channel
/// stays forced, until a command carries an arm generation newer than the one
/// at the trip (armGenNewer).
inline constexpr uint8_t kWatchdogTripped = 0x01;
inline constexpr uint8_t kUnconfigured = 0x02;   ///< no configuration (set exactly when epoch is 0)
inline constexpr uint8_t kMailboxPending = 0x04; ///< the aux has a mailbox fragment to send
inline constexpr uint8_t kKnown = 0x07;
} // namespace status_flag

/// True if arm generation `a` is newer than `b`, with u16 wrap-around:
/// `a` is up to 32767 steps after `b`.
constexpr bool armGenNewer(uint16_t a, uint16_t b)
{
    const uint16_t diff = static_cast<uint16_t>(a - b);
    return diff != 0U && diff < 0x8000U;
}

/// Full-scale duty on the wire: ±32767 is ±1.0; -32768 is malformed.
inline constexpr int16_t kDutyFullScale = 32767;

/// Duty in [-1, 1] to its wire value, clamped and rounded; NaN gives 0.
inline int16_t dutyToWire(float duty)
{
    if (std::isnan(duty)) {
        return 0;
    }
    const float clamped = duty > 1.0F ? 1.0F : (duty < -1.0F ? -1.0F : duty);
    return static_cast<int16_t>(std::lround(clamped * static_cast<float>(kDutyFullScale)));
}

constexpr float dutyFromWire(int16_t value)
{
    return static_cast<float>(value) / static_cast<float>(kDutyFullScale);
}

/// Matches the values of the local cascade controller's mode param.
enum class ControlMode : uint8_t { OpenLoop = 0, Velocity = 1, Position = 2 };

struct ClosedLoopCommand {
    ControlMode mode = ControlMode::OpenLoop;
    float setpoint = 0; ///< duty, rad/s or rad, according to mode
    uint32_t counter = 0; ///< changes only on a fresh command receipt
};

/// One channel's command fields; only those of its class are encoded.
struct ChannelCommand {
    int16_t duty = 0;         ///< motor
    uint16_t output_us = 0;   ///< servo: pulse to output now, 0 = no pulses
    uint16_t fallback_us = 0; ///< servo: pulse after a watchdog trip, 0 = no pulses
    ClosedLoopCommand closed_loop;
};

struct CyclicCommand {
    uint16_t arm_gen = 0;
    uint8_t flags = 0;
    uint16_t force_mask = 0; ///< bit i: motor channel i is forced (PWM low); only motor channels
    uint16_t epoch = 0;
    std::array<ChannelCommand, kMaxChannels> channels{};
};

struct PidTelemetry {
    float error = 0;
    float p_term = 0;
    float i_term = 0;
    float d_term = 0;
    float integrator = 0;
};

struct ClosedLoopState {
    float position = 0;
    float velocity = 0;
    float duty = 0;
    float velocity_target = 0;
    bool waiting_for_command = false;
    PidTelemetry vel;
    PidTelemetry pos;
};

/// One channel's state fields; only those of its class are encoded.
struct ChannelState {
    int32_t count = 0; ///< encoder
    /// Encoder: when `count` was sampled, in µs after the start of the
    /// previous **cyclic** exchange (the one before the exchange carrying
    /// this reply); mailbox exchanges between them don't count.
    uint32_t sample_offset_us = 0;
    ClosedLoopState closed_loop;
};

struct CyclicState {
    uint16_t session_id = 0;
    uint16_t epoch = 0;
    uint8_t status = 0;
    uint16_t fault_mask = 0; ///< bit i: channel i has a hardware fault
    std::array<ChannelState, kMaxChannels> channels{};
};

/// Which layout a cyclic frame decoded with.
enum class Image : uint8_t {
    Configured, ///< the caller's layout
    Empty,      ///< the empty image: the peer has no configuration
};

/// Encode a cyclic request (DriveLink). Fields that break the layout rules
/// (see decodeCommand) are encoded as given; the caller keeps them valid.
/// @return The frame size, or 0 if it does not fit.
size_t encodeCommand(const Layout &layout, uint8_t node_id, uint8_t seq, const CyclicCommand &command, uint8_t *out,
                     size_t capacity);

/// Decode a cyclic request for `node_id` with `layout`. Malformed: reserved
/// flag bits, a force bit on a channel that is not a motor (or past the
/// last), a duty of -32768, or epoch 0 with a nonempty layout (or nonzero
/// with an empty one). On failure `header` and `command` are unchanged.
FrameError decodeCommand(const Layout &layout, uint8_t node_id, const uint8_t *data, size_t len, FrameHeader &header,
                         CyclicCommand &command);

/// Encode a cyclic reply (aux). @return The frame size, or 0 if it does not fit.
size_t encodeState(const Layout &layout, uint8_t node_id, uint8_t seq, const CyclicState &state, uint8_t *out,
                   size_t capacity);

/// Decode a cyclic reply from `node_id` with `layout`. Malformed: reserved
/// status bits, a fault bit past the last channel, an epoch that breaks the
/// empty-image rule, or "unconfigured" not set exactly when the epoch is 0.
FrameError decodeState(const Layout &layout, uint8_t node_id, const uint8_t *data, size_t len, FrameHeader &header,
                       CyclicState &state);

/// The aux's decoder: `layout`, then the empty image. Returns the error of
/// the `layout` attempt when both fail.
FrameError decodeRequest(const Layout &layout, uint8_t node_id, const uint8_t *data, size_t len, FrameHeader &header,
                         CyclicCommand &command, Image &image);

/// DriveLink's decoder: `layout`, then the empty image. Returns the error of
/// the `layout` attempt when both fail.
FrameError decodeReply(const Layout &layout, uint8_t node_id, const uint8_t *data, size_t len, FrameHeader &header,
                       CyclicState &state, Image &image);

/// Like decodeReply, using caller-owned scratch, which may be modified on failure.
/// Inspect scratch only after success. Header and image are unchanged on failure.
FrameError decodeReplyIntoScratch(const Layout &layout, uint8_t node_id, const uint8_t *data, size_t len,
                                  FrameHeader &header, CyclicState &scratch, Image &image);

} // namespace drivelink::protocol::aux_link
