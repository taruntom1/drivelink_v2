#include "doctest.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>

#include "drivelink/protocol/aux_link/cyclic.hpp"

namespace al = drivelink::protocol::aux_link;

namespace {

/// Motor, encoder, servo, encoder: every raw class and two field sets in a row.
al::Layout mixedLayout()
{
    al::Layout layout;
    REQUIRE(layout.add(al::ChannelClass::Motor));
    REQUIRE(layout.add(al::ChannelClass::Encoder));
    REQUIRE(layout.add(al::ChannelClass::Servo));
    REQUIRE(layout.add(al::ChannelClass::Encoder));
    return layout;
}

al::CyclicCommand mixedCommand()
{
    al::CyclicCommand c;
    c.arm_gen = 0x1234;
    c.flags = al::command_flag::kMailboxFollows;
    c.force_mask = 0x0001;
    c.epoch = 0x0102;
    c.channels[0].duty = -16384;
    c.channels[2].output_us = 1500;
    c.channels[2].fallback_us = 1450;
    return c;
}

al::CyclicState mixedState()
{
    al::CyclicState s;
    s.session_id = 0xBEEF;
    s.epoch = 0x0102;
    s.status = al::status_flag::kMailboxPending | al::status_flag::kWatchdogTripped;
    s.fault_mask = 0x0004;
    s.channels[1].count = -123456;
    s.channels[1].sample_offset_us = 250;
    s.channels[3].count = std::numeric_limits<int32_t>::max();
    s.channels[3].sample_offset_us = 0xFFFFFFFF;
    return s;
}

} // namespace

TEST_CASE("Aux layout: lengths follow the channel list")
{
    al::Layout empty;
    CHECK(empty.commandFrameBytes() == 13);
    CHECK(empty.stateFrameBytes() == 13);
    CHECK(al::kEmptyCyclicFrameBytes == 13);

    const al::Layout layout = mixedLayout();
    CHECK(layout.size() == 4);
    CHECK(layout.commandPayloadBytes() == 7 + 2 + 0 + 4 + 0);
    CHECK(layout.statePayloadBytes() == 7 + 0 + 8 + 0 + 8);

    al::Layout full;
    for (size_t i = 0; i < al::kMaxChannels; ++i) {
        REQUIRE(full.add(al::ChannelClass::Servo));
    }
    CHECK_FALSE(full.add(al::ChannelClass::Motor));
    CHECK(full.commandFrameBytes() == 77);
    CHECK_FALSE(empty.add(static_cast<al::ChannelClass>(0)));
    CHECK_FALSE(empty.add(static_cast<al::ChannelClass>(5)));
    CHECK(empty.empty());
    CHECK(layout == mixedLayout());
    CHECK_FALSE(layout == empty);
}

TEST_CASE("Aux closed-loop cyclic: mixed raw, basic and full fields")
{
    al::Layout layout;
    REQUIRE(layout.add(al::ChannelClass::ClosedLoop));
    REQUIRE(layout.add(al::ChannelClass::Encoder));
    REQUIRE(layout.add(al::ChannelClass::ClosedLoop, al::Telemetry::Full));
    REQUIRE(layout.add(al::ChannelClass::Servo));
    CHECK_FALSE(layout.add(al::ChannelClass::Motor, al::Telemetry::Full));
    al::Layout basic = layout;
    basic.clear();
    REQUIRE(basic.add(al::ChannelClass::ClosedLoop));
    REQUIRE(basic.add(al::ChannelClass::Encoder));
    REQUIRE(basic.add(al::ChannelClass::ClosedLoop));
    REQUIRE(basic.add(al::ChannelClass::Servo));
    CHECK(basic != layout);

    al::CyclicCommand command;
    command.epoch = 1;
    command.force_mask = 0b0101;
    command.channels[0].closed_loop = {al::ControlMode::Velocity, -2.5F, 0x12345678};
    command.channels[2].closed_loop = {al::ControlMode::Position, 1.25F, UINT32_MAX};
    command.channels[3].output_us = 1500;
    std::array<uint8_t, al::kMaxCommandFrameBytes> buf{};
    const size_t n = al::encodeCommand(layout, 0, 5, command, buf.data(), buf.size());
    REQUIRE(n == 13 + 9 + 9 + 4);
    constexpr std::array<uint8_t, 9> field{1, 0, 0, 0x20, 0xC0, 0x78, 0x56, 0x34, 0x12};
    const size_t offset = al::kHeaderBytes + al::kCommandHeaderBytes;
    CHECK(std::equal(field.begin(), field.end(), buf.begin() + offset));

    al::FrameHeader header;
    al::CyclicCommand got;
    REQUIRE(al::decodeCommand(layout, 0, buf.data(), n, header, got) == al::FrameError::None);
    CHECK(got.force_mask == 0b0101);
    CHECK(got.channels[0].closed_loop.setpoint == -2.5F);
    CHECK(got.channels[2].closed_loop.mode == al::ControlMode::Position);
    CHECK(got.channels[2].closed_loop.counter == UINT32_MAX);
    CHECK(got.channels[3].output_us == 1500);
    CHECK(al::decodeCommand(layout, 0, buf.data(), n - 1, header, got) == al::FrameError::Short);
    buf[offset] = 3;
    REQUIRE(al::sealFrame(buf.data(), buf.size(), {al::Kind::CyclicRequest, 0, 5}, layout.commandPayloadBytes()) == n);
    CHECK(al::decodeCommand(layout, 0, buf.data(), n, header, got) == al::FrameError::Malformed);
    CHECK(got.channels[0].closed_loop.mode == al::ControlMode::Velocity);
    command.channels[0].closed_loop.setpoint = std::numeric_limits<float>::infinity();
    CHECK(al::encodeCommand(layout, 0, 5, command, buf.data(), buf.size()) == 0);

    al::CyclicState state;
    state.epoch = 1;
    state.channels[0].closed_loop.position = 1.5F;
    state.channels[0].closed_loop.waiting_for_command = true;
    state.channels[0].closed_loop.pos.integrator = 25;
    state.channels[1].count = -80;
    state.channels[2].closed_loop.duty = -0.5F;
    state.channels[2].closed_loop.vel = {1, 2, 3, 4, 5};
    state.channels[2].closed_loop.pos = {-1, -2, -3, -4, -5};
    std::array<uint8_t, al::kMaxStateFrameBytes> reply{};
    const size_t m = al::encodeState(layout, 0, 5, state, reply.data(), reply.size());
    REQUIRE(m == 13 + 17 + 8 + 57);
    al::CyclicState reading;
    REQUIRE(al::decodeState(layout, 0, reply.data(), m, header, reading) == al::FrameError::None);
    CHECK(reading.channels[0].closed_loop.position == 1.5F);
    CHECK(reading.channels[0].closed_loop.waiting_for_command);
    CHECK(reading.channels[0].closed_loop.pos.integrator == 0);
    CHECK(reading.channels[1].count == -80);
    CHECK(reading.channels[2].closed_loop.duty == -0.5F);
    CHECK(reading.channels[2].closed_loop.vel.integrator == 5);
    CHECK(reading.channels[2].closed_loop.pos.integrator == -5);
    CHECK(al::decodeState(basic, 0, reply.data(), m, header, reading) == al::FrameError::Crc);
    reply[al::kHeaderBytes + al::kStateHeaderBytes + 16] = 0x02;
    REQUIRE(al::sealFrame(reply.data(), reply.size(), {al::Kind::CyclicReply, 0, 5}, layout.statePayloadBytes()) == m);
    CHECK(al::decodeState(layout, 0, reply.data(), m, header, reading) == al::FrameError::Malformed);
    CHECK(reading.channels[0].closed_loop.waiting_for_command);
}

TEST_CASE("Aux duty conversion")
{
    CHECK(al::dutyToWire(1.0F) == 32767);
    CHECK(al::dutyToWire(-1.0F) == -32767);
    CHECK(al::dutyToWire(2.0F) == 32767);
    CHECK(al::dutyToWire(-5.0F) == -32767);
    CHECK(al::dutyToWire(0.5F) == 16384);
    CHECK(al::dutyToWire(std::nanf("")) == 0);
    CHECK(al::dutyFromWire(-32767) == doctest::Approx(-1.0));
    CHECK(al::dutyFromWire(al::dutyToWire(0.25F)) == doctest::Approx(0.25).epsilon(1e-4));
}

TEST_CASE("Aux cyclic command: round trip and exact length")
{
    const al::Layout layout = mixedLayout();
    std::array<uint8_t, al::kMaxCommandFrameBytes> buf{};
    const size_t n = al::encodeCommand(layout, 3, 200, mixedCommand(), buf.data(), buf.size());
    REQUIRE(n == layout.commandFrameBytes());
    CHECK(al::encodeCommand(layout, 3, 200, mixedCommand(), buf.data(), n - 1) == 0);

    al::FrameHeader h;
    al::CyclicCommand c;
    REQUIRE(al::decodeCommand(layout, 3, buf.data(), n, h, c) == al::FrameError::None);
    CHECK(h.node_id == 3);
    CHECK(h.seq == 200);
    CHECK(c.arm_gen == 0x1234);
    CHECK(c.flags == al::command_flag::kMailboxFollows);
    CHECK(c.force_mask == 1);
    CHECK(c.epoch == 0x0102);
    CHECK(c.channels[0].duty == -16384);
    CHECK(c.channels[2].output_us == 1500);
    CHECK(c.channels[2].fallback_us == 1450);
    CHECK(al::decodeCommand(layout, 3, buf.data(), n - 1, h, c) == al::FrameError::Short);
}

TEST_CASE("Aux cyclic command: golden frame")
{
    // docs/protocol/aux-link.md, "Golden frames": one motor and one servo.
    al::Layout layout;
    layout.add(al::ChannelClass::Motor);
    layout.add(al::ChannelClass::Servo);
    al::CyclicCommand c;
    c.arm_gen = 2;
    c.flags = al::command_flag::kMailboxFollows;
    c.force_mask = 0;
    c.epoch = 1;
    c.channels[0].duty = al::dutyToWire(-0.5F);
    c.channels[1].output_us = 1500;
    c.channels[1].fallback_us = 1500;
    std::array<uint8_t, 19> buf{};
    REQUIRE(al::encodeCommand(layout, 0, 5, c, buf.data(), buf.size()) == 19);
    const std::array<uint8_t, 19> golden{0x03, 0x01, 0x00, 0x05, 0x02, 0x00, 0x01, 0x00, 0x00, 0x01, 0x00, 0x00, 0xC0, 0xDC, 0x05, 0xDC, 0x05, 0xE0, 0xF2};
    CHECK(buf == golden);
}

TEST_CASE("Aux cyclic: golden empty images")
{
    // docs/protocol/aux-link.md, "Golden frames".
    std::array<uint8_t, 13> buf{};
    REQUIRE(al::encodeCommand(al::Layout{}, 0, 0, al::CyclicCommand{}, buf.data(), buf.size()) == 13);
    CHECK(buf == std::array<uint8_t, 13>{0x03, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xB0, 0xC3});

    al::CyclicState reset;
    reset.session_id = 0x0042;
    reset.status = al::status_flag::kUnconfigured;
    REQUIRE(al::encodeState(al::Layout{}, 0, 0, reset, buf.data(), buf.size()) == 13);
    CHECK(buf == std::array<uint8_t, 13>{0x03, 0x81, 0x00, 0x00, 0x42, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0xEB, 0xF4});
}

TEST_CASE("Aux cyclic state: round trip and exact length")
{
    const al::Layout layout = mixedLayout();
    std::array<uint8_t, al::kMaxStateFrameBytes> buf{};
    const size_t n = al::encodeState(layout, 3, 199, mixedState(), buf.data(), buf.size());
    REQUIRE(n == layout.stateFrameBytes());

    al::FrameHeader h;
    al::CyclicState s;
    REQUIRE(al::decodeState(layout, 3, buf.data(), n, h, s) == al::FrameError::None);
    CHECK(h.kind == al::Kind::CyclicReply);
    CHECK(h.seq == 199);
    CHECK(s.session_id == 0xBEEF);
    CHECK(s.epoch == 0x0102);
    CHECK(s.status == (al::status_flag::kMailboxPending | al::status_flag::kWatchdogTripped));
    CHECK(s.fault_mask == 4);
    CHECK(s.channels[1].count == -123456);
    CHECK(s.channels[1].sample_offset_us == 250);
    CHECK(s.channels[3].count == std::numeric_limits<int32_t>::max());
    CHECK(s.channels[3].sample_offset_us == 0xFFFFFFFF);
    CHECK(al::decodeState(layout, 3, buf.data(), n - 1, h, s) == al::FrameError::Short);
}

TEST_CASE("Aux cyclic: malformed fields")
{
    const al::Layout layout = mixedLayout();
    std::array<uint8_t, al::kMaxStateFrameBytes> buf{};
    al::FrameHeader h{al::Kind::MailboxReply, 77, 66};

    SUBCASE("command")
    {
        al::CyclicCommand got;
        got.arm_gen = 0xAAAA;
        auto expectMalformed = [&](const al::Layout &l, const al::CyclicCommand &c) {
            const size_t n = al::encodeCommand(l, 1, 1, c, buf.data(), buf.size());
            REQUIRE(n > 0);
            CHECK(al::decodeCommand(l, 1, buf.data(), n, h, got) == al::FrameError::Malformed);
        };
        auto c = mixedCommand();
        c.flags = 0x04;
        expectMalformed(layout, c);
        c = mixedCommand();
        c.force_mask = 0x0002; // channel 1 is an encoder
        expectMalformed(layout, c);
        c = mixedCommand();
        c.force_mask = 0x0004; // channel 2 is a servo
        expectMalformed(layout, c);
        c = mixedCommand();
        c.force_mask = 0x0010; // channel 4 does not exist
        expectMalformed(layout, c);
        c = mixedCommand();
        c.channels[0].duty = -32768;
        expectMalformed(layout, c);
        c = mixedCommand();
        c.epoch = 0;
        expectMalformed(layout, c);
        al::CyclicCommand empty;
        empty.epoch = 1;
        expectMalformed(al::Layout{}, empty);
        CHECK(got.arm_gen == 0xAAAA);
    }
    SUBCASE("state")
    {
        al::CyclicState got;
        got.session_id = 0x5555;
        auto expectMalformed = [&](const al::Layout &l, const al::CyclicState &s) {
            const size_t n = al::encodeState(l, 1, 1, s, buf.data(), buf.size());
            REQUIRE(n > 0);
            CHECK(al::decodeState(l, 1, buf.data(), n, h, got) == al::FrameError::Malformed);
        };
        auto s = mixedState();
        s.status |= 0x08;
        expectMalformed(layout, s);
        s = mixedState();
        s.fault_mask = 0x8000;
        expectMalformed(layout, s);
        s = mixedState();
        s.status |= al::status_flag::kUnconfigured; // with a nonzero epoch
        expectMalformed(layout, s);
        al::CyclicState empty; // epoch 0 without "unconfigured"
        expectMalformed(al::Layout{}, empty);
        CHECK(got.session_id == 0x5555);
    }
    CHECK(h.node_id == 77);
    CHECK(h.seq == 66);
}

TEST_CASE("Aux cyclic: a request is not a reply")
{
    const al::Layout layout = mixedLayout();
    std::array<uint8_t, al::kMaxStateFrameBytes> buf{};
    REQUIRE(al::encodeCommand(layout, 1, 1, mixedCommand(), buf.data(), buf.size()) > 0);
    al::FrameHeader h;
    al::CyclicState s;
    CHECK(al::decodeState(layout, 1, buf.data(), buf.size(), h, s) == al::FrameError::Kind);
}

TEST_CASE("Aux cyclic: decoding falls back to the empty image")
{
    const al::Layout layout = mixedLayout();
    std::array<uint8_t, al::kMaxStateFrameBytes> buf{};
    buf.fill(0xFF); // what a transport clocks past a shorter frame
    al::FrameHeader h;
    al::Image image = al::Image::Configured;

    SUBCASE("DriveLink reads a reset aux")
    {
        al::CyclicState reset;
        reset.session_id = 0x0042;
        reset.status = al::status_flag::kUnconfigured;
        REQUIRE(al::encodeState(al::Layout{}, 2, 0, reset, buf.data(), buf.size()) == 13);
        al::CyclicState s;
        REQUIRE(al::decodeReply(layout, 2, buf.data(), layout.stateFrameBytes(), h, s, image) ==
                al::FrameError::None);
        CHECK(image == al::Image::Empty);
        CHECK(s.session_id == 0x0042);
        CHECK(s.epoch == 0);
    }
    SUBCASE("the aux reads a DriveLink without a session")
    {
        REQUIRE(al::encodeCommand(al::Layout{}, 2, 9, al::CyclicCommand{}, buf.data(), buf.size()) == 13);
        al::CyclicCommand c;
        REQUIRE(al::decodeRequest(layout, 2, buf.data(), layout.commandFrameBytes(), h, c, image) ==
                al::FrameError::None);
        CHECK(image == al::Image::Empty);
        CHECK(h.seq == 9);
    }
    SUBCASE("the configured layout comes first")
    {
        const size_t n = al::encodeState(layout, 2, 0, mixedState(), buf.data(), buf.size());
        al::CyclicState s;
        REQUIRE(al::decodeReply(layout, 2, buf.data(), n, h, s, image) == al::FrameError::None);
        CHECK(image == al::Image::Configured);
    }
    SUBCASE("garbage keeps the configured layout's error")
    {
        buf[0] = al::kVersion;
        buf[1] = static_cast<uint8_t>(al::Kind::CyclicReply);
        al::CyclicState s;
        CHECK(al::decodeReply(layout, 2, buf.data(), buf.size(), h, s, image) == al::FrameError::Crc);
        al::CyclicCommand c;
        buf[1] = static_cast<uint8_t>(al::Kind::CyclicRequest);
        CHECK(al::decodeRequest(layout, 2, buf.data(), buf.size(), h, c, image) == al::FrameError::Crc);
    }
}

TEST_CASE("Aux cyclic: the new-session flag and a node id mismatch")
{
    const al::Layout layout = mixedLayout();
    std::array<uint8_t, al::kMaxStateFrameBytes> buf{};
    auto c = mixedCommand();
    c.flags = al::command_flag::kMailboxFollows | al::command_flag::kNewSession;
    const size_t n = al::encodeCommand(layout, 6, 1, c, buf.data(), buf.size());
    al::FrameHeader h;
    al::CyclicCommand got;
    REQUIRE(al::decodeCommand(layout, 6, buf.data(), n, h, got) == al::FrameError::None);
    CHECK(got.flags == 0x03);
    CHECK(al::decodeCommand(layout, 7, buf.data(), n, h, got) == al::FrameError::NodeId);
    al::Image image = al::Image::Configured;
    CHECK(al::decodeRequest(layout, 7, buf.data(), n, h, got, image) == al::FrameError::NodeId);

    const size_t m = al::encodeState(layout, 6, 1, mixedState(), buf.data(), buf.size());
    al::CyclicState s;
    CHECK(al::decodeReply(layout, 5, buf.data(), m, h, s, image) == al::FrameError::NodeId);
}

TEST_CASE("Aux arm generation: newer with wrap-around")
{
    CHECK(al::armGenNewer(1, 0));
    CHECK(al::armGenNewer(0, 0xFFFF));
    CHECK(al::armGenNewer(0x8000, 1));
    CHECK_FALSE(al::armGenNewer(5, 5));
    CHECK_FALSE(al::armGenNewer(4, 5));
    CHECK_FALSE(al::armGenNewer(0xFFFF, 0));
    CHECK_FALSE(al::armGenNewer(0x8000, 0)); // half the range away is not newer
    CHECK(al::armGenNewer(0x7FFF, 0));
}

TEST_CASE("Aux cyclic: 13-byte layouts that look like the empty image")
{
    std::array<uint8_t, al::kMaxStateFrameBytes> buf{};
    al::FrameHeader h;
    al::Image image = al::Image::Empty;

    SUBCASE("an encoder-only command")
    {
        al::Layout layout;
        layout.add(al::ChannelClass::Encoder);
        REQUIRE(layout.commandFrameBytes() == al::kEmptyCyclicFrameBytes);
        al::CyclicCommand c;
        c.epoch = 9;
        REQUIRE(al::encodeCommand(layout, 1, 1, c, buf.data(), buf.size()) == 13);
        al::CyclicCommand got;
        REQUIRE(al::decodeRequest(layout, 1, buf.data(), 13, h, got, image) == al::FrameError::None);
        CHECK(image == al::Image::Configured);
        CHECK(got.epoch == 9);
        REQUIRE(al::encodeCommand(al::Layout{}, 1, 2, al::CyclicCommand{}, buf.data(), buf.size()) == 13);
        REQUIRE(al::decodeRequest(layout, 1, buf.data(), 13, h, got, image) == al::FrameError::None);
        CHECK(image == al::Image::Empty);
    }
    SUBCASE("a motor and servo state")
    {
        al::Layout layout;
        layout.add(al::ChannelClass::Motor);
        layout.add(al::ChannelClass::Servo);
        REQUIRE(layout.stateFrameBytes() == al::kEmptyCyclicFrameBytes);
        al::CyclicState s;
        s.epoch = 3;
        s.fault_mask = 0x0003;
        REQUIRE(al::encodeState(layout, 1, 1, s, buf.data(), buf.size()) == 13);
        al::CyclicState got;
        REQUIRE(al::decodeReply(layout, 1, buf.data(), 13, h, got, image) == al::FrameError::None);
        CHECK(image == al::Image::Configured);
        CHECK(got.fault_mask == 3);
        al::CyclicState reset;
        reset.status = al::status_flag::kUnconfigured;
        REQUIRE(al::encodeState(al::Layout{}, 1, 1, reset, buf.data(), buf.size()) == 13);
        REQUIRE(al::decodeReply(layout, 1, buf.data(), 13, h, got, image) == al::FrameError::None);
        CHECK(image == al::Image::Empty);
    }
}

TEST_CASE("Aux cyclic: reusing reply scratch clears data absent from the next image")
{
    al::Layout full, basic;
    REQUIRE(full.add(al::ChannelClass::ClosedLoop, al::Telemetry::Full));
    REQUIRE(basic.add(al::ChannelClass::ClosedLoop, al::Telemetry::Basic));
    al::CyclicState reply, scratch;
    reply.epoch = 1;
    reply.channels[0].closed_loop.vel.integrator = 3.F;
    std::array<uint8_t, al::kMaxStateFrameBytes> buf{};
    al::FrameHeader header;
    al::Image image = al::Image::Empty;

    auto n = al::encodeState(full, 1, 1, reply, buf.data(), buf.size());
    REQUIRE(al::decodeReplyIntoScratch(full, 1, buf.data(), n, header, scratch, image) == al::FrameError::None);
    CHECK(image == al::Image::Configured);
    CHECK(scratch.channels[0].closed_loop.vel.integrator == 3.F);
    n = al::encodeState(basic, 1, 2, reply, buf.data(), buf.size());
    REQUIRE(al::decodeReplyIntoScratch(basic, 1, buf.data(), n, header, scratch, image) == al::FrameError::None);
    CHECK(scratch.channels[0].closed_loop.vel.integrator == 0.F);

    reply.epoch = 0;
    reply.status = al::status_flag::kUnconfigured;
    n = al::encodeState(al::Layout{}, 1, 3, reply, buf.data(), buf.size());
    scratch.channels[0].count = 123;
    REQUIRE(al::decodeReplyIntoScratch(full, 1, buf.data(), n, header, scratch, image) == al::FrameError::None);
    CHECK(image == al::Image::Empty);
    CHECK(scratch.channels[0].count == 0);
    CHECK(scratch.epoch == 0);
}

TEST_CASE("Aux cyclic: 16 channels use every mask bit")
{
    al::Layout layout;
    for (size_t i = 0; i < al::kMaxChannels; ++i) {
        REQUIRE(layout.add(al::ChannelClass::Motor));
    }
    std::array<uint8_t, al::kMaxStateFrameBytes> buf{};
    al::CyclicCommand c;
    c.epoch = 1;
    c.force_mask = 0xFFFF;
    for (size_t i = 0; i < al::kMaxChannels; ++i) {
        c.channels[i].duty = static_cast<int16_t>(i * 1000 - 8000);
    }
    const size_t n = al::encodeCommand(layout, 0, 0, c, buf.data(), buf.size());
    REQUIRE(n == layout.commandFrameBytes());
    al::FrameHeader h;
    al::CyclicCommand got;
    REQUIRE(al::decodeCommand(layout, 0, buf.data(), n, h, got) == al::FrameError::None);
    CHECK(got.force_mask == 0xFFFF);
    CHECK(got.channels[15].duty == 7000);

    al::CyclicState s;
    s.epoch = 1;
    s.fault_mask = 0xFFFF;
    const size_t m = al::encodeState(layout, 0, 0, s, buf.data(), buf.size());
    al::CyclicState gs;
    REQUIRE(al::decodeState(layout, 0, buf.data(), m, h, gs) == al::FrameError::None);
    CHECK(gs.fault_mask == 0xFFFF);
}

TEST_CASE("Aux cyclic: random bytes decode only as frames that re-encode exactly")
{
    const al::Layout layout = mixedLayout();
    std::array<uint8_t, al::kMaxStateFrameBytes> buf{};
    uint32_t lcg = 99;
    for (int round = 0; round < 20000; ++round) {
        for (auto &b : buf) {
            lcg = lcg * 1664525U + 1013904223U;
            b = static_cast<uint8_t>(lcg >> 24U);
        }
        // Give the header a fair chance so the CRC and field checks run.
        buf[0] = al::kVersion;
        buf[1] = static_cast<uint8_t>((round % 2) != 0 ? al::Kind::CyclicReply : al::Kind::CyclicRequest);
        buf[2] = 1;
        al::FrameHeader h;
        al::Image image = al::Image::Configured;
        al::CyclicCommand c;
        al::CyclicState s;
        const size_t len = static_cast<size_t>(round) % buf.size();
        std::array<uint8_t, al::kMaxStateFrameBytes> again{};
        if (al::decodeRequest(layout, 1, buf.data(), len, h, c, image) == al::FrameError::None) {
            const al::Layout &used = image == al::Image::Empty ? al::Layout{} : layout;
            const size_t n = al::encodeCommand(used, h.node_id, h.seq, c, again.data(), again.size());
            REQUIRE(n > 0);
            CHECK(std::equal(again.begin(), again.begin() + static_cast<long>(n), buf.begin()));
        }
        if (al::decodeReply(layout, 1, buf.data(), len, h, s, image) == al::FrameError::None) {
            const al::Layout &used = image == al::Image::Empty ? al::Layout{} : layout;
            const size_t n = al::encodeState(used, h.node_id, h.seq, s, again.data(), again.size());
            REQUIRE(n > 0);
            CHECK(std::equal(again.begin(), again.begin() + static_cast<long>(n), buf.begin()));
        }
    }
}
