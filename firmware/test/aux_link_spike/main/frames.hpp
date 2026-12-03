#pragma once

// Aux link frames for the spike, built with the Phase 1 codecs
// (protocol/include/drivelink/protocol/aux_link/).

#include <cstddef>
#include <cstdint>
#include <cstring>

#include "drivelink/protocol/aux_link/channels.hpp"
#include "drivelink/protocol/aux_link/cyclic.hpp"
#include "drivelink/protocol/aux_link/frame.hpp"
#include "drivelink/protocol/aux_link/mailbox.hpp"
#include "stats.hpp"

namespace spike {

namespace al = drivelink::protocol::aux_link;

/// The channel layouts the spike runs:
///   raw   4 motors + 4 encoders (DriveLink's raw-I/O case): 21 B down, 45 B up
///   max   16 encoders (the longest frame a layout allows): 13 B down, 141 B up
///   servo 4 servos (an I2C servo aux): 29 B down, 13 B up
///   empty no channels (before CONFIGURE): 13 B each way
enum class LayoutKind : uint8_t { Raw, Max, Servo, Empty };

inline const char *layoutName(LayoutKind k)
{
    switch (k) {
    case LayoutKind::Raw:
        return "raw";
    case LayoutKind::Max:
        return "max";
    case LayoutKind::Servo:
        return "servo";
    case LayoutKind::Empty:
        return "empty";
    }
    return "?";
}

inline bool parseLayout(const char *s, LayoutKind &out)
{
    if (strcmp(s, "raw") == 0) {
        out = LayoutKind::Raw;
    } else if (strcmp(s, "max") == 0) {
        out = LayoutKind::Max;
    } else if (strcmp(s, "servo") == 0) {
        out = LayoutKind::Servo;
    } else if (strcmp(s, "empty") == 0) {
        out = LayoutKind::Empty;
    } else {
        return false;
    }
    return true;
}

inline al::Layout makeLayout(LayoutKind k)
{
    al::Layout l;
    switch (k) {
    case LayoutKind::Raw:
        for (int i = 0; i < 4; ++i) {
            l.add(al::ChannelClass::Motor);
        }
        for (int i = 0; i < 4; ++i) {
            l.add(al::ChannelClass::Encoder);
        }
        break;
    case LayoutKind::Max:
        for (size_t i = 0; i < al::kMaxChannels; ++i) {
            l.add(al::ChannelClass::Encoder);
        }
        break;
    case LayoutKind::Servo:
        for (int i = 0; i < 4; ++i) {
            l.add(al::ChannelClass::Servo);
        }
        break;
    case LayoutKind::Empty:
        break;
    }
    return l;
}

/// The epoch both sides use for a configured layout (0 for the empty one).
inline uint16_t layoutEpoch(const al::Layout &l) { return l.empty() ? 0 : 7; }

/// Index of the first encoder channel, or -1.
inline int firstEncoder(const al::Layout &l)
{
    for (size_t i = 0; i < l.size(); ++i) {
        if (l.at(i) == al::ChannelClass::Encoder) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

inline constexpr size_t roundUp4(size_t n) { return (n + 3U) & ~static_cast<size_t>(3U); }

/// Count a frame check result.
inline void countFrame(FrameCounts &c, al::FrameError e)
{
    switch (e) {
    case al::FrameError::None:
        ++c.ok;
        break;
    case al::FrameError::Short:
        ++c.short_;
        break;
    case al::FrameError::Version:
        ++c.version;
        break;
    case al::FrameError::Kind:
        ++c.kind;
        break;
    case al::FrameError::Crc:
        ++c.crc;
        break;
    case al::FrameError::NodeId:
        ++c.node;
        break;
    case al::FrameError::Malformed:
        ++c.malformed;
        break;
    }
}

/// A mailbox frame with a recognisable payload (no fragment stream: the spike
/// checks transport, not the endpoint).
inline size_t buildMailbox(uint8_t *out, size_t cap, al::Kind kind, uint8_t node, uint8_t seq)
{
    uint8_t payload[al::kMailboxPayloadBytes];
    for (size_t i = 0; i < sizeof(payload); ++i) {
        payload[i] = static_cast<uint8_t>(seq + i);
    }
    al::FrameHeader h{kind, node, seq};
    return al::encodeFrame(out, cap, h, payload, sizeof(payload));
}

inline al::FrameError checkMailbox(const uint8_t *data, size_t len, al::Kind expected, uint8_t node,
                                   al::FrameHeader &h)
{
    return al::checkFrame(data, len, al::kMailboxPayloadBytes, expected, node, h);
}

} // namespace spike
