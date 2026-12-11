#include "doctest.h"

#include <array>
#include <cstdint>

#include "drivelink/protocol/aux_link/frame.hpp"
#include "drivelink/protocol/crc.hpp"

namespace al = drivelink::protocol::aux_link;

TEST_CASE("Aux link frame: round trip at the exact length")
{
    const std::array<uint8_t, 3> payload{0x11, 0x22, 0x33};
    std::array<uint8_t, al::frameBytes(3)> frame{};
    const al::FrameHeader header{al::Kind::MailboxReply, 0x2A, 7};
    REQUIRE(al::encodeFrame(frame.data(), frame.size(), header, payload.data(), payload.size()) == 9);

    CHECK(frame[0] == al::kVersion);
    CHECK(frame[1] == 0x82);
    CHECK(frame[2] == 0x2A);
    CHECK(frame[3] == 7);
    CHECK(frame[4] == 0x11);
    const uint16_t crc = drivelink::protocol::crc16Ccitt(frame.data(), 7);
    CHECK(frame[7] == (crc & 0xFF));
    CHECK(frame[8] == (crc >> 8));

    al::FrameHeader got;
    REQUIRE(al::checkFrame(frame.data(), frame.size(), 3, al::Kind::MailboxReply, 0x2A, got) == al::FrameError::None);
    CHECK(got.kind == al::Kind::MailboxReply);
    CHECK(got.node_id == 0x2A);
    CHECK(got.seq == 7);
}

TEST_CASE("Aux link frame: a frame without payload")
{
    std::array<uint8_t, al::kFrameOverhead> frame{};
    REQUIRE(al::encodeFrame(frame.data(), frame.size(), {al::Kind::CyclicRequest, 0, 0}, nullptr, 0) == 6);
    const uint16_t crc = drivelink::protocol::crc16Ccitt(frame.data(), 4);
    CHECK(frame == std::array<uint8_t, 6>{0x03, 0x01, 0x00, 0x00, static_cast<uint8_t>(crc & 0xFF),
                                          static_cast<uint8_t>(crc >> 8)});
}

TEST_CASE("Aux link frame: trailing padding is ignored")
{
    std::array<uint8_t, 12> buf{};
    buf.fill(0xFF);
    const uint8_t payload = 0x5A;
    REQUIRE(al::encodeFrame(buf.data(), buf.size(), {al::Kind::CyclicReply, 1, 2}, &payload, 1) == 7);
    al::FrameHeader got;
    CHECK(al::checkFrame(buf.data(), buf.size(), 1, al::Kind::CyclicReply, 1, got) == al::FrameError::None);
    CHECK(buf[7] == 0xFF);
}

TEST_CASE("Aux link frame: sealFrame wraps a payload built in place")
{
    std::array<uint8_t, 8> buf{};
    buf[al::kHeaderBytes] = 0xAB;
    buf[al::kHeaderBytes + 1] = 0xCD;
    REQUIRE(al::sealFrame(buf.data(), buf.size(), {al::Kind::CyclicRequest, 3, 9}, 2) == 8);
    al::FrameHeader got;
    REQUIRE(al::checkFrame(buf.data(), buf.size(), 2, al::Kind::CyclicRequest, 3, got) == al::FrameError::None);
    CHECK(buf[al::kHeaderBytes] == 0xAB);
    CHECK(got.seq == 9);
}

TEST_CASE("Aux link frame: encoding fails without writing")
{
    std::array<uint8_t, 6> buf{};
    buf.fill(0xEE);
    const uint8_t payload = 1;
    CHECK(al::encodeFrame(buf.data(), buf.size(), {}, &payload, 1) == 0);
    CHECK(al::encodeFrame(nullptr, 64, {}, &payload, 1) == 0);
    CHECK(al::encodeFrame(buf.data(), buf.size(), {}, nullptr, 1) == 0);
    CHECK(al::sealFrame(buf.data(), 5, {}, 0) == 0);
    for (uint8_t b : buf) {
        CHECK(b == 0xEE);
    }
}

TEST_CASE("Aux link frame: malformed input is rejected in order")
{
    const std::array<uint8_t, 2> payload{1, 2};
    std::array<uint8_t, 8> good{};
    REQUIRE(al::encodeFrame(good.data(), good.size(), {al::Kind::CyclicReply, 4, 5}, payload.data(), 2) == 8);
    al::FrameHeader got{al::Kind::MailboxRequest, 99, 98};

    SUBCASE("short")
    {
        CHECK(al::checkFrame(good.data(), 7, 2, al::Kind::CyclicReply, 4, got) == al::FrameError::Short);
        CHECK(al::checkFrame(nullptr, 8, 2, al::Kind::CyclicReply, 4, got) == al::FrameError::Short);
    }
    SUBCASE("version")
    {
        auto bad = good;
        bad[0] = 1;
        CHECK(al::checkFrame(bad.data(), bad.size(), 2, al::Kind::CyclicReply, 4, got) == al::FrameError::Version);
    }
    SUBCASE("kind: the wrong direction, the wrong exchange, not a kind")
    {
        CHECK(al::checkFrame(good.data(), good.size(), 2, al::Kind::CyclicRequest, 4, got) == al::FrameError::Kind);
        CHECK(al::checkFrame(good.data(), good.size(), 2, al::Kind::MailboxReply, 4, got) == al::FrameError::Kind);
        auto bad = good;
        bad[1] = 0x03;
        CHECK(al::checkFrame(bad.data(), bad.size(), 2, al::Kind::CyclicReply, 4, got) == al::FrameError::Kind);
    }
    SUBCASE("crc: every byte is covered")
    {
        for (size_t i = 2; i < good.size(); ++i) {
            auto bad = good;
            bad[i] ^= 0x01;
            CHECK(al::checkFrame(bad.data(), bad.size(), 2, al::Kind::CyclicReply, 4, got) == al::FrameError::Crc);
        }
    }
    SUBCASE("node id, checked after the CRC")
    {
        CHECK(al::checkFrame(good.data(), good.size(), 2, al::Kind::CyclicReply, 5, got) == al::FrameError::NodeId);
        auto bad = good;
        bad[2] = 5; // a corrupted node id is a CRC error first
        CHECK(al::checkFrame(bad.data(), bad.size(), 2, al::Kind::CyclicReply, 5, got) == al::FrameError::Crc);
    }
    SUBCASE("decoded at another layout's length")
    {
        CHECK(al::checkFrame(good.data(), good.size(), 1, al::Kind::CyclicReply, 4, got) == al::FrameError::Crc);
    }
    CHECK(got.node_id == 99);
    CHECK(got.seq == 98);
}

TEST_CASE("Aux link frame: kind helpers")
{
    CHECK(al::isKind(0x01));
    CHECK(al::isKind(0x82));
    CHECK_FALSE(al::isKind(0x00));
    CHECK_FALSE(al::isKind(0x80));
    CHECK_FALSE(al::isReply(al::Kind::MailboxRequest));
    CHECK(al::isReply(al::Kind::CyclicReply));
}
