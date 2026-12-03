#include "drivelink/protocol/aux_link/cyclic.hpp"

#include "drivelink/protocol/wire_codec.hpp"

namespace drivelink::protocol::aux_link {
namespace {

uint16_t channelMask(const Layout &layout)
{
    return static_cast<uint16_t>((1UL << layout.size()) - 1UL);
}

uint16_t motorMask(const Layout &layout)
{
    uint16_t mask = 0;
    for (size_t i = 0; i < layout.size(); ++i) {
        if (layout.at(i) == ChannelClass::Motor) {
            mask = static_cast<uint16_t>(mask | (1U << i));
        }
    }
    return mask;
}

bool epochFits(const Layout &layout, uint16_t epoch)
{
    return layout.empty() == (epoch == 0U);
}

} // namespace

size_t encodeCommand(const Layout &layout, uint8_t node_id, uint8_t seq, const CyclicCommand &command, uint8_t *out,
                     size_t capacity)
{
    const size_t payload = layout.commandPayloadBytes();
    if (out == nullptr || capacity < frameBytes(payload)) {
        return 0;
    }
    wire::Writer w(&out[kHeaderBytes], payload);
    w.appendU16Le(command.arm_gen);
    w.appendU8(command.flags);
    w.appendU16Le(command.force_mask);
    w.appendU16Le(command.epoch);
    for (size_t i = 0; i < layout.size(); ++i) {
        const ChannelCommand &c = command.channels[i];
        switch (layout.at(i)) {
        case ChannelClass::Motor:
            w.appendI16Le(c.duty);
            break;
        case ChannelClass::Servo:
            w.appendU16Le(c.output_us);
            w.appendU16Le(c.fallback_us);
            break;
        case ChannelClass::Encoder:
            break;
        }
    }
    if (!w.ok() || w.size() != payload) {
        return 0;
    }
    return sealFrame(out, capacity, {Kind::CyclicRequest, node_id, seq}, payload);
}

FrameError decodeCommand(const Layout &layout, uint8_t node_id, const uint8_t *data, size_t len, FrameHeader &header,
                         CyclicCommand &command)
{
    const size_t payload = layout.commandPayloadBytes();
    FrameHeader h;
    const FrameError error = checkFrame(data, len, payload, Kind::CyclicRequest, node_id, h);
    if (error != FrameError::None) {
        return error;
    }
    wire::Reader r(&data[kHeaderBytes], payload);
    CyclicCommand c;
    c.arm_gen = r.readU16Le();
    c.flags = r.readU8();
    c.force_mask = r.readU16Le();
    c.epoch = r.readU16Le();
    if ((c.flags & ~command_flag::kKnown) != 0U || (c.force_mask & ~motorMask(layout)) != 0U ||
        !epochFits(layout, c.epoch)) {
        return FrameError::Malformed;
    }
    for (size_t i = 0; i < layout.size(); ++i) {
        ChannelCommand &ch = c.channels[i];
        switch (layout.at(i)) {
        case ChannelClass::Motor:
            ch.duty = r.readI16Le();
            if (ch.duty < -kDutyFullScale) {
                return FrameError::Malformed;
            }
            break;
        case ChannelClass::Servo:
            ch.output_us = r.readU16Le();
            ch.fallback_us = r.readU16Le();
            break;
        case ChannelClass::Encoder:
            break;
        }
    }
    if (!r.done()) {
        return FrameError::Malformed;
    }
    header = h;
    command = c;
    return FrameError::None;
}

size_t encodeState(const Layout &layout, uint8_t node_id, uint8_t seq, const CyclicState &state, uint8_t *out,
                   size_t capacity)
{
    const size_t payload = layout.statePayloadBytes();
    if (out == nullptr || capacity < frameBytes(payload)) {
        return 0;
    }
    wire::Writer w(&out[kHeaderBytes], payload);
    w.appendU16Le(state.session_id);
    w.appendU16Le(state.epoch);
    w.appendU8(state.status);
    w.appendU16Le(state.fault_mask);
    for (size_t i = 0; i < layout.size(); ++i) {
        if (layout.at(i) == ChannelClass::Encoder) {
            w.appendI32Le(state.channels[i].count);
            w.appendU32Le(state.channels[i].sample_offset_us);
        }
    }
    if (!w.ok() || w.size() != payload) {
        return 0;
    }
    return sealFrame(out, capacity, {Kind::CyclicReply, node_id, seq}, payload);
}

FrameError decodeState(const Layout &layout, uint8_t node_id, const uint8_t *data, size_t len, FrameHeader &header,
                       CyclicState &state)
{
    const size_t payload = layout.statePayloadBytes();
    FrameHeader h;
    const FrameError error = checkFrame(data, len, payload, Kind::CyclicReply, node_id, h);
    if (error != FrameError::None) {
        return error;
    }
    wire::Reader r(&data[kHeaderBytes], payload);
    CyclicState s;
    s.session_id = r.readU16Le();
    s.epoch = r.readU16Le();
    s.status = r.readU8();
    s.fault_mask = r.readU16Le();
    const bool unconfigured = (s.status & status_flag::kUnconfigured) != 0U;
    if ((s.status & ~status_flag::kKnown) != 0U || (s.fault_mask & ~channelMask(layout)) != 0U ||
        !epochFits(layout, s.epoch) || unconfigured != (s.epoch == 0U)) {
        return FrameError::Malformed;
    }
    for (size_t i = 0; i < layout.size(); ++i) {
        if (layout.at(i) == ChannelClass::Encoder) {
            s.channels[i].count = r.readI32Le();
            s.channels[i].sample_offset_us = r.readU32Le();
        }
    }
    if (!r.done()) {
        return FrameError::Malformed;
    }
    header = h;
    state = s;
    return FrameError::None;
}

FrameError decodeRequest(const Layout &layout, uint8_t node_id, const uint8_t *data, size_t len, FrameHeader &header,
                         CyclicCommand &command, Image &image)
{
    const FrameError error = decodeCommand(layout, node_id, data, len, header, command);
    if (error == FrameError::None) {
        image = Image::Configured;
        return error;
    }
    if (!layout.empty() && decodeCommand(Layout{}, node_id, data, len, header, command) == FrameError::None) {
        image = Image::Empty;
        return FrameError::None;
    }
    return error;
}

FrameError decodeReply(const Layout &layout, uint8_t node_id, const uint8_t *data, size_t len, FrameHeader &header,
                       CyclicState &state, Image &image)
{
    const FrameError error = decodeState(layout, node_id, data, len, header, state);
    if (error == FrameError::None) {
        image = Image::Configured;
        return error;
    }
    if (!layout.empty() && decodeState(Layout{}, node_id, data, len, header, state) == FrameError::None) {
        image = Image::Empty;
        return FrameError::None;
    }
    return error;
}

} // namespace drivelink::protocol::aux_link
