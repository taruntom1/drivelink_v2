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
        if (isMotorChannel(layout.at(i))) {
            mask = static_cast<uint16_t>(mask | (1U << i));
        }
    }
    return mask;
}

bool epochFits(const Layout &layout, uint16_t epoch)
{
    return layout.empty() == (epoch == 0U);
}

bool commandValid(const ClosedLoopCommand &c)
{
    return static_cast<uint8_t>(c.mode) <= static_cast<uint8_t>(ControlMode::Position) && std::isfinite(c.setpoint);
}

bool finite(const PidTelemetry &t)
{
    return std::isfinite(t.error) && std::isfinite(t.p_term) && std::isfinite(t.i_term) &&
           std::isfinite(t.d_term) && std::isfinite(t.integrator);
}

bool stateValid(const ClosedLoopState &s, Telemetry telemetry)
{
    return std::isfinite(s.position) && std::isfinite(s.velocity) && std::isfinite(s.duty) &&
           std::isfinite(s.velocity_target) &&
           (telemetry == Telemetry::Basic || (finite(s.vel) && finite(s.pos)));
}

void writePid(wire::Writer &w, const PidTelemetry &t)
{
    w.appendF32Le(t.error);
    w.appendF32Le(t.p_term);
    w.appendF32Le(t.i_term);
    w.appendF32Le(t.d_term);
    w.appendF32Le(t.integrator);
}

PidTelemetry readPid(wire::Reader &r)
{
    return {r.readF32Le(), r.readF32Le(), r.readF32Le(), r.readF32Le(), r.readF32Le()};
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
        case ChannelClass::ClosedLoop:
            if (!commandValid(c.closed_loop)) {
                return 0;
            }
            w.appendU8(static_cast<uint8_t>(c.closed_loop.mode));
            w.appendF32Le(c.closed_loop.setpoint);
            w.appendU32Le(c.closed_loop.counter);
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
        case ChannelClass::ClosedLoop:
            ch.closed_loop = {static_cast<ControlMode>(r.readU8()), r.readF32Le(), r.readU32Le()};
            if (!commandValid(ch.closed_loop)) {
                return FrameError::Malformed;
            }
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
    if (out == nullptr || capacity < frameBytes(payload) || frameBytes(payload) > kMaxStateFrameBytes) {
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
        if (layout.at(i) == ChannelClass::ClosedLoop) {
            const ClosedLoopState &s = state.channels[i].closed_loop;
            const Telemetry telemetry = layout.telemetryAt(i);
            if (!stateValid(s, telemetry)) {
                return 0;
            }
            w.appendF32Le(s.position);
            w.appendF32Le(s.velocity);
            w.appendF32Le(s.duty);
            w.appendF32Le(s.velocity_target);
            w.appendU8(s.waiting_for_command ? 1U : 0U);
            if (telemetry == Telemetry::Full) {
                writePid(w, s.vel);
                writePid(w, s.pos);
            }
        }
    }
    if (!w.ok() || w.size() != payload) {
        return 0;
    }
    return sealFrame(out, capacity, {Kind::CyclicReply, node_id, seq}, payload);
}

static FrameError decodeStateIntoScratch(const Layout &layout, uint8_t node_id, const uint8_t *data, size_t len,
                                         FrameHeader &header, CyclicState &s)
{
    const size_t payload = layout.statePayloadBytes();
    if (frameBytes(payload) > kMaxStateFrameBytes) {
        return FrameError::Malformed;
    }
    FrameHeader h;
    const FrameError error = checkFrame(data, len, payload, Kind::CyclicReply, node_id, h);
    if (error != FrameError::None) {
        return error;
    }
    wire::Reader r(&data[kHeaderBytes], payload);
    s.session_id = r.readU16Le();
    s.epoch = r.readU16Le();
    s.status = r.readU8();
    s.fault_mask = r.readU16Le();
    const bool unconfigured = (s.status & status_flag::kUnconfigured) != 0U;
    if ((s.status & ~status_flag::kKnown) != 0U || (s.fault_mask & ~channelMask(layout)) != 0U ||
        !epochFits(layout, s.epoch) || unconfigured != (s.epoch == 0U)) {
        return FrameError::Malformed;
    }
    s.channels.fill(ChannelState{});
    for (size_t i = 0; i < layout.size(); ++i) {
        if (layout.at(i) == ChannelClass::Encoder) {
            s.channels[i].count = r.readI32Le();
            s.channels[i].sample_offset_us = r.readU32Le();
        }
        if (layout.at(i) == ChannelClass::ClosedLoop) {
            ClosedLoopState &ch = s.channels[i].closed_loop;
            const Telemetry telemetry = layout.telemetryAt(i);
            ch.position = r.readF32Le();
            ch.velocity = r.readF32Le();
            ch.duty = r.readF32Le();
            ch.velocity_target = r.readF32Le();
            const uint8_t flags = r.readU8();
            ch.waiting_for_command = flags != 0U;
            if (telemetry == Telemetry::Full) {
                ch.vel = readPid(r);
                ch.pos = readPid(r);
            }
            if (flags > 1U || !stateValid(ch, telemetry)) {
                return FrameError::Malformed;
            }
        }
    }
    if (!r.done()) {
        return FrameError::Malformed;
    }
    header = h;
    return FrameError::None;
}

FrameError decodeState(const Layout &layout, uint8_t node_id, const uint8_t *data, size_t len, FrameHeader &header,
                       CyclicState &state)
{
    CyclicState scratch;
    const auto error = decodeStateIntoScratch(layout, node_id, data, len, header, scratch);
    if (error == FrameError::None) {
        state = scratch;
    }
    return error;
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
    CyclicState scratch;
    const auto error = decodeReplyIntoScratch(layout, node_id, data, len, header, scratch, image);
    if (error == FrameError::None) {
        state = scratch;
    }
    return error;
}

FrameError decodeReplyIntoScratch(const Layout &layout, uint8_t node_id, const uint8_t *data, size_t len,
                                  FrameHeader &header, CyclicState &scratch, Image &image)
{
    const FrameError error = decodeStateIntoScratch(layout, node_id, data, len, header, scratch);
    if (error == FrameError::None) {
        image = Image::Configured;
        return error;
    }
    if (!layout.empty() &&
        decodeStateIntoScratch(Layout{}, node_id, data, len, header, scratch) == FrameError::None) {
        image = Image::Empty;
        return FrameError::None;
    }
    return error;
}

} // namespace drivelink::protocol::aux_link
