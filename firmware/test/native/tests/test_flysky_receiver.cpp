#include "doctest.h"

#include "drivelink/protocol/wire_codec.hpp"
#include "mod_flysky_receiver/receiver.hpp"

#include <algorithm>
#include <array>
#include <numeric>
#include <span>

using namespace mod_flysky_receiver;

namespace {

using Frame = std::array<uint8_t, 32>;

// Reference frame from IBusBM's documented channel packet example.
constexpr Frame kReferenceFrame{
    0x20, 0x40, 0xdb, 0x05, 0xdc, 0x05, 0x54, 0x05, 0xdc, 0x05, 0xe8, 0x03,
    0xd0, 0x07, 0xd2, 0x05, 0xe8, 0x03, 0xdc, 0x05, 0xdc, 0x05, 0xdc, 0x05,
    0xdc, 0x05, 0xdc, 0x05, 0xdc, 0x05, 0xda, 0xf3,
};
constexpr RawChannels kReferenceChannels{1499, 1500, 1364, 1500, 1000, 2000, 1490, 1000, 1500, 1500};
constexpr RawChannels kDistinctChannels{999, 1000, 1250, 1500, 1750, 2000, 2001, 0, 4095, 1501};

Frame makeFrame(const RawChannels &channels, uint8_t length = 0x20, uint8_t command = 0x40)
{
    Frame frame{};
    drivelink::protocol::wire::Writer writer(frame.data(), frame.size());
    writer.appendU8(length);
    writer.appendU8(command);
    for (const auto channel : channels) {
        writer.appendU16Le(channel);
    }
    for (size_t i = 0; i < 4; ++i) {
        writer.appendU16Le(1500);
    }
    const auto sum = std::accumulate(frame.begin(), frame.end() - 2, 0U);
    writer.appendU16Le(static_cast<uint16_t>(0xffff - sum));
    return frame;
}

} // namespace

TEST_CASE("FlySky receiver decodes the reference frame across every split point")
{
    const std::span frame{kReferenceFrame};
    for (size_t split = 0; split < frame.size(); ++split) {
        CAPTURE(split);
        Receiver receiver;
        CHECK_FALSE(receiver.ingest(frame.first(split), 100));
        CHECK_FALSE(receiver.sample().has_value());
        REQUIRE(receiver.ingest(frame.subspan(split), 200));
        REQUIRE(receiver.sample().has_value());
        CHECK(receiver.sample()->raw == kReferenceChannels);
        CHECK(receiver.sample()->received_us == 200);
    }
}

TEST_CASE("FlySky receiver handles noise and back-to-back frames with a header in the payload")
{
    RawChannels slots = kDistinctChannels;
    slots[2] = 0x4020;
    RawChannels expected = kDistinctChannels;
    expected[2] = 0x0020;
    const auto first = makeFrame(slots);
    const auto second = makeFrame(kDistinctChannels);

    Decoder decoder;
    RawChannels decoded{};
    for (const auto noise : {0x40, 0x19, 0x20, 0x21, 0x20}) {
        CHECK_FALSE(decoder.push(static_cast<uint8_t>(noise), decoded));
    }
    for (const auto *frame : {&first, &second}) {
        for (size_t i = 0; i < frame->size() - 1; ++i) {
            CHECK_FALSE(decoder.push((*frame)[i], decoded));
        }
        REQUIRE(decoder.push(frame->back(), decoded));
        CHECK(decoded == (frame == &first ? expected : kDistinctChannels));
    }

    std::array<uint8_t, 64> stream{};
    std::copy(first.begin(), first.end(), stream.begin());
    std::copy(second.begin(), second.end(), stream.begin() + first.size());
    Receiver receiver;
    REQUIRE(receiver.ingest(stream, 100));
    REQUIRE(receiver.sample().has_value());
    CHECK(receiver.sample()->raw == kDistinctChannels);
    CHECK(receiver.sample()->received_us == 100);
}

TEST_CASE("FlySky receiver rejects bad length, command and checksum without touching the sample")
{
    Receiver receiver;
    REQUIRE(receiver.ingest(kReferenceFrame, 500));
    REQUIRE(receiver.sample().has_value());
    const auto original = *receiver.sample();

    const auto bad_length = makeFrame(kDistinctChannels, 0x1f);
    const auto bad_command = makeFrame(kDistinctChannels, 0x20, 0x41);
    auto bad_checksum = makeFrame(kDistinctChannels);
    bad_checksum[24] ^= 0x01; // A slot outside the ten published channels.
    const std::array invalid_frames{bad_length, bad_command, bad_checksum};
    for (const auto &frame : invalid_frames) {
        CHECK_FALSE(receiver.ingest(frame, 600));
        REQUIRE(receiver.sample().has_value());
        CHECK(receiver.sample()->raw == original.raw);
        CHECK(receiver.sample()->normalized == original.normalized);
        CHECK(receiver.sample()->received_us == original.received_us);
    }
    CHECK(receiver.ageUs(700) == 200U);
}

TEST_CASE("FlySky receiver recovers a valid header inside a truncated candidate")
{
    const auto valid = makeFrame(kDistinctChannels);
    for (const size_t prefix_size : {2U, 12U, 31U}) {
        CAPTURE(prefix_size);
        Receiver receiver;
        CHECK_FALSE(receiver.ingest(std::span{kReferenceFrame}.first(prefix_size), 100));
        CHECK_FALSE(receiver.sample().has_value());
        REQUIRE(receiver.ingest(valid, 200));
        REQUIRE(receiver.sample().has_value());
        CHECK(receiver.sample()->raw == kDistinctChannels);
        CHECK(receiver.sample()->received_us == 200);
    }
}

TEST_CASE("FlySky receiver reset discards a partial frame and preserves the retained sample")
{
    Receiver receiver;
    REQUIRE(receiver.ingest(kReferenceFrame, 100));
    const auto next = makeFrame(kDistinctChannels);
    const std::span frame{next};

    CHECK_FALSE(receiver.ingest(frame.first(12), 200));
    receiver.resetDecoder();
    CHECK_FALSE(receiver.ingest(frame.subspan(12), 300));
    REQUIRE(receiver.sample().has_value());
    CHECK(receiver.sample()->raw == kReferenceChannels);
    CHECK(receiver.sample()->received_us == 100);
    REQUIRE(receiver.ingest(next, 400));
    CHECK(receiver.sample()->raw == kDistinctChannels);
    CHECK(receiver.sample()->received_us == 400);
}

TEST_CASE("FlySky receiver scales and clamps channels without changing their raw values")
{
    Receiver receiver;
    REQUIRE(receiver.ingest(makeFrame(kDistinctChannels), 100));
    REQUIRE(receiver.sample().has_value());
    CHECK(receiver.sample()->raw == kDistinctChannels);
    const auto &normalized = receiver.sample()->normalized;
    const std::array<float, kChannelCount> expected{-1, -1, -0.5f, 0, 0.5f, 1, 1, -1, 1, 0.002f};
    for (size_t i = 0; i < kChannelCount; ++i) {
        CAPTURE(i);
        CHECK(normalized[i] == doctest::Approx(expected[i]));
    }
}

TEST_CASE("FlySky receiver applies valid asymmetric edits to the next frame on one channel")
{
    Receiver receiver;
    RawChannels channels{};
    channels.fill(1500);
    channels[0] = 1300;
    channels[1] = 1300;
    REQUIRE(receiver.ingest(makeFrame(channels), 100));
    const auto original = *receiver.sample();

    REQUIRE(receiver.setCalibration(0, {1200, 1400, 2000}));
    CHECK_FALSE(receiver.setCalibration(0, {1400, 1400, 2000}));
    CHECK_FALSE(receiver.setCalibration(0, {1200, 1400, 1400}));
    CHECK_FALSE(receiver.setCalibration(0, {1600, 1400, 1200}));
    CHECK_FALSE(receiver.setCalibration(kChannelCount, {1200, 1400, 2000}));
    CHECK(receiver.sample()->normalized == original.normalized);
    CHECK(receiver.sample()->received_us == original.received_us);

    REQUIRE(receiver.ingest(makeFrame(channels), 200));
    CHECK(receiver.sample()->normalized[0] == doctest::Approx(-0.5f));
    CHECK(receiver.sample()->normalized[1] == doctest::Approx(-0.4f));
    channels[0] = 1700;
    REQUIRE(receiver.ingest(makeFrame(channels), 300));
    CHECK(receiver.sample()->normalized[0] == doctest::Approx(0.5f));
    CHECK(receiver.sample()->normalized[1] == doctest::Approx(-0.4f));
}

TEST_CASE("FlySky receiver uses exact timeout, retains stale values and recovers")
{
    Receiver receiver;
    CHECK(receiver.freshness(0) == Freshness::Waiting);
    CHECK_FALSE(receiver.sample().has_value());
    CHECK_FALSE(receiver.ageUs(0).has_value());
    REQUIRE(receiver.ingest(kReferenceFrame, 0));
    const auto original = *receiver.sample();

    CHECK(receiver.ageUs(0) == 0U);
    CHECK(receiver.freshness(99'999) == Freshness::Fresh);
    CHECK(receiver.freshness(100'000) == Freshness::Stale);
    CHECK(receiver.ageUs(100'000) == 100'000U);
    receiver.setTimeoutUs(200'000);
    CHECK(receiver.freshness(100'000) == Freshness::Fresh);
    receiver.setTimeoutUs(50'000);
    CHECK(receiver.freshness(100'001) == Freshness::Stale);
    CHECK(receiver.ageUs(100'001) == 100'001U);
    CHECK(receiver.sample()->raw == original.raw);
    CHECK(receiver.sample()->normalized == original.normalized);
    CHECK(receiver.sample()->received_us == original.received_us);

    REQUIRE(receiver.ingest(makeFrame(kDistinctChannels), 100'002));
    CHECK(receiver.freshness(100'002) == Freshness::Fresh);
    CHECK(receiver.ageUs(100'002) == 0U);
    CHECK(receiver.sample()->received_us == 100'002);
    CHECK(receiver.sample()->raw == kDistinctChannels);
    CHECK(receiver.sample()->normalized[0] == -1.0f);
    CHECK(receiver.sample()->normalized[4] == 0.5f);
}
