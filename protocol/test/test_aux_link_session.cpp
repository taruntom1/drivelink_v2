#include "doctest.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <limits>
#include <vector>

#include "drivelink/protocol/aux_link/session.hpp"

namespace al = drivelink::protocol::aux_link;

namespace {

al::Hello sampleHello()
{
    al::Hello h;
    h.fw_major = 0;
    h.fw_minor = 3;
    h.fw_patch = 1;
    h.build_id = 0xDEADBEEF;
    h.mcu = al::McuKind::Stm32f411;
    h.unique_id_len = 12;
    for (uint8_t i = 0; i < 12; ++i) {
        h.unique_id[i] = static_cast<uint8_t>(0xA0 + i);
    }
    h.transport = al::Transport::I2c;
    h.program = al::Program::App;
    h.max_channels = 8;
    h.max_command_bytes = 45;
    h.max_state_bytes = 77;
    h.pin_count = 2;
    // PA0: TIM2 CH1 or TIM5 CH1 (encoder A, motor and servo PWM), and a GPIO.
    h.pins[0].code = 0x00;
    h.pins[0].capability_count = 3;
    h.pins[0].capabilities[0] = {al::pin_function::kEncoderA | al::pin_function::kMotorPwm |
                                     al::pin_function::kServoPwm,
                                 al::PeripheralKind::Timer, 2, 1};
    h.pins[0].capabilities[1] = {al::pin_function::kEncoderA | al::pin_function::kMotorPwm |
                                     al::pin_function::kServoPwm,
                                 al::PeripheralKind::Timer, 5, 1};
    h.pins[0].capabilities[2] = {al::pin_function::kMotorDir, al::PeripheralKind::Gpio, 0, 0};
    // PA15: pulled up at reset.
    h.pins[1].code = 0x0F;
    h.pins[1].flags = al::pin_flag::kUnsafeAtReset;
    h.pins[1].capability_count = 1;
    h.pins[1].capabilities[0] = {al::pin_function::kEncoderA, al::PeripheralKind::Timer, 2, 1};
    return h;
}

al::ConfigureRequest sampleConfigure()
{
    al::ConfigureRequest q;
    q.timeout_ms = 35;
    q.epoch = 0x0203;
    q.count = 3;
    q.channels[0].cls = al::ChannelClass::Motor;
    q.channels[0].motor = {0x08, 0x09, 25000};
    q.channels[1].cls = al::ChannelClass::Encoder;
    q.channels[1].encoder = {0x00, 0x01, true, 1000};
    q.channels[2].cls = al::ChannelClass::Servo;
    q.channels[2].servo = {0x1A, 50};
    return q;
}

} // namespace

TEST_CASE("Aux session: message ids")
{
    CHECK(al::msg::responseTo(al::msg::kHelloRequest) == al::msg::kHelloResponse);
    CHECK(al::msg::kConfigureResponse == 0x82);
    CHECK(al::msg::isRequest(al::msg::kCountersRequest));
    CHECK_FALSE(al::msg::isRequest(0x00));
    CHECK_FALSE(al::msg::isRequest(0x7F));
    CHECK_FALSE(al::msg::isRequest(al::msg::kStartResponse));
    CHECK(al::decodeEmptyRequest(nullptr, 0));
    const uint8_t extra = 0;
    CHECK_FALSE(al::decodeEmptyRequest(&extra, 1));
}

TEST_CASE("Aux session: HELLO round trip, exact length and malformed input")
{
    const al::Hello h = sampleHello();
    std::array<uint8_t, al::kMaxMessageBytes> buf{};
    const size_t n = al::encodeHello(h, buf.data(), buf.size());
    REQUIRE(n == al::kHelloFixedBytes + 12 + al::pinEntryBytes(3) + al::pinEntryBytes(1));
    CHECK(al::encodeHello(h, buf.data(), n - 1) == 0);

    al::Hello got;
    REQUIRE(al::decodeHello(buf.data(), n, got));
    CHECK(got.link_version == al::kVersion);
    CHECK(got.fw_minor == 3);
    CHECK(got.fw_patch == 1);
    CHECK(got.build_id == 0xDEADBEEF);
    CHECK(got.mcu == al::McuKind::Stm32f411);
    CHECK(got.unique_id == h.unique_id);
    CHECK(got.transport == al::Transport::I2c);
    CHECK(got.max_command_bytes == 45);
    CHECK(got.max_state_bytes == 77);
    REQUIRE(got.pin_count == 2);
    CHECK(got.pins[0].capability_count == 3);
    CHECK(got.pins[0].capabilities[1].unit == 5);
    CHECK(got.pins[0].capabilities[2].peripheral == al::PeripheralKind::Gpio);
    CHECK(got.pins[1].flags == al::pin_flag::kUnsafeAtReset);

    al::Hello untouched;
    untouched.build_id = 7;
    CHECK_FALSE(al::decodeHello(buf.data(), n - 1, untouched));
    CHECK_FALSE(al::decodeHello(buf.data(), n + 1, untouched));
    CHECK_FALSE(al::decodeHello(nullptr, n, untouched));

    auto corrupt = [&](size_t offset, uint8_t value) {
        auto bad = buf;
        bad[offset] = value;
        return al::decodeHello(bad.data(), n, untouched);
    };
    CHECK_FALSE(corrupt(0, 1));                          // previous link version
    CHECK_FALSE(corrupt(11, 3));                         // MCU kind
    CHECK_FALSE(corrupt(12, 17));                        // unique id too long
    CHECK_FALSE(corrupt(13 + 12, 0));                    // transport
    CHECK_FALSE(corrupt(13 + 12 + 1, 2));                // program
    CHECK_FALSE(corrupt(13 + 12 + 2, 17));               // max channels
    const size_t pins = al::kHelloFixedBytes + 12;       // first pin entry
    CHECK_FALSE(corrupt(pins - 1, al::kMaxPins + 1));    // pin count
    CHECK_FALSE(corrupt(pins + 1, 0x02));                // reserved pin flag
    CHECK_FALSE(corrupt(pins + 2, 5));                   // capability count
    CHECK_FALSE(corrupt(pins + 3, 0));                   // no function
    CHECK_FALSE(corrupt(pins + 3, 0x20));                // unknown function
    CHECK_FALSE(corrupt(pins + 4, 6));                   // unknown peripheral
    CHECK(untouched.build_id == 7);

    al::Hello bad = h;
    bad.pins[0].capabilities[0].functions = 0;
    CHECK(al::encodeHello(bad, buf.data(), buf.size()) == 0);
}

TEST_CASE("Aux session: the largest HELLO fits one message")
{
    al::Hello h = sampleHello();
    h.unique_id_len = al::kMaxUniqueIdBytes;
    h.pin_count = al::kMaxPins;
    for (size_t i = 0; i < al::kMaxPins; ++i) {
        h.pins[i].code = static_cast<uint8_t>(i);
        h.pins[i].capability_count = al::kMaxCapabilities;
        for (auto &c : h.pins[i].capabilities) {
            c = {al::pin_function::kAll, al::PeripheralKind::Pcnt, al::kAnyUnit, al::kAnyUnit};
        }
    }
    std::array<uint8_t, al::kMaxMessageBytes> buf{};
    const size_t n = al::encodeHello(h, buf.data(), buf.size());
    CHECK(n == al::kMaxHelloBytes);
    al::Hello got;
    REQUIRE(al::decodeHello(buf.data(), n, got));
    CHECK(got.pins[47].capabilities[3].unit == al::kAnyUnit);

    h.pin_count = al::kMaxPins + 1;
    CHECK(al::encodeHello(h, buf.data(), buf.size()) == 0);
}

TEST_CASE("Aux session: CONFIGURE request")
{
    const al::ConfigureRequest q = sampleConfigure();
    std::array<uint8_t, al::kMaxConfigureBytes> buf{};
    const size_t n = al::encodeConfigureRequest(q, buf.data(), buf.size());
    REQUIRE(n == 5 + 7 + 6 + 4);
    CHECK(al::encodeConfigureRequest(q, buf.data(), n - 1) == 0);

    al::ConfigureRequest got;
    REQUIRE(al::decodeConfigureRequest(buf.data(), n, got));
    CHECK(got.timeout_ms == 35);
    CHECK(got.epoch == 0x0203);
    REQUIRE(got.count == 3);
    CHECK(got.channels[0].motor.pwm_freq_hz == 25000);
    CHECK(got.channels[0].motor.dir_pin == 0x09);
    CHECK(got.channels[1].encoder.pullup);
    CHECK(got.channels[1].encoder.glitch_ns == 1000);
    CHECK(got.channels[2].servo.pwm_pin == 0x1A);
    CHECK(got.channels[2].servo.pwm_freq_hz == 50);

    const al::Layout layout = al::layoutOf(got);
    REQUIRE(layout.size() == 3);
    CHECK(layout.at(1) == al::ChannelClass::Encoder);

    al::ConfigureRequest untouched;
    untouched.timeout_ms = 99;
    CHECK_FALSE(al::decodeConfigureRequest(buf.data(), n - 1, untouched));
    CHECK_FALSE(al::decodeConfigureRequest(buf.data(), n + 1, untouched));
    auto corrupt = [&](size_t offset, uint8_t value) {
        auto bad = buf;
        bad[offset] = value;
        return al::decodeConfigureRequest(bad.data(), n, untouched);
    };
    {
        auto bad = buf; // epoch 0
        bad[2] = 0;
        bad[3] = 0;
        CHECK_FALSE(al::decodeConfigureRequest(bad.data(), n, untouched));
    }
    CHECK_FALSE(corrupt(4, 0));       // no channels
    CHECK_FALSE(corrupt(4, 17));      // too many channels
    CHECK_FALSE(corrupt(5, 5));       // unknown class
    CHECK_FALSE(corrupt(5 + 7 + 3, 0x02)); // reserved encoder flag
    CHECK(untouched.timeout_ms == 99);

    al::ConfigureRequest bad = q;
    bad.epoch = 0;
    CHECK(al::encodeConfigureRequest(bad, buf.data(), buf.size()) == 0);
    bad = q;
    bad.count = 0;
    CHECK(al::encodeConfigureRequest(bad, buf.data(), buf.size()) == 0);
    bad = q;
    bad.channels[1].cls = static_cast<al::ChannelClass>(9);
    CHECK(al::encodeConfigureRequest(bad, buf.data(), buf.size()) == 0);
}

TEST_CASE("Aux session: closed-loop CONFIGURE record and mixed layout")
{
    auto q = sampleConfigure();
    auto &closed = q.channels[q.count++];
    closed.cls = al::ChannelClass::ClosedLoop;
    closed.motor = {8, 9, 25000};
    closed.encoder = {6, 7, true, 1000};
    closed.control_hz = 1000;
    closed.telemetry = al::Telemetry::Full;
    std::array<uint8_t, al::kMaxConfigureBytes> buf{};
    const size_t n = al::encodeConfigureRequest(q, buf.data(), buf.size());
    REQUIRE(n == 37);
    constexpr std::array<uint8_t, 15> expected{4, 8, 9, 0xA8, 0x61, 0, 0, 6, 7, 1, 0xE8, 3, 0xE8, 3, 1};
    CHECK(std::equal(expected.begin(), expected.end(), buf.begin() + n - expected.size()));
    al::ConfigureRequest got;
    REQUIRE(al::decodeConfigureRequest(buf.data(), n, got));
    REQUIRE(got.count == 4);
    CHECK(got.channels[3].control_hz == 1000);
    CHECK(got.channels[3].encoder.pullup);
    CHECK(al::layoutOf(got).telemetryAt(3) == al::Telemetry::Full);
    CHECK(al::layoutOf(got).stateFrameBytes() == 13 + 8 + 57);
    CHECK_FALSE(al::decodeConfigureRequest(buf.data(), n - 1, got));
    buf[n - 1] = 2;
    CHECK_FALSE(al::decodeConfigureRequest(buf.data(), n, got));
    CHECK(got.channels[3].telemetry == al::Telemetry::Full);

    q.count = static_cast<uint8_t>(al::kMaxChannels);
    q.channels.fill(closed);
    CHECK(al::encodeConfigureRequest(q, buf.data(), buf.size()) == al::kMaxConfigureBytes);
    CHECK(al::encodeConfigureRequest(q, buf.data(), buf.size() - 1) == 0);
}

TEST_CASE("Aux session: closed-loop parameter, reset and acknowledgement bodies")
{
    al::ClosedLoopParams set;
    set.address = {0x8102, 3, 0x12345678};
    set.vel = {1, 2, 3, 4};
    set.pos = {5, 6, 7, 8};
    set.duty_limit = 0.5F;
    set.velocity_limit = 10;
    set.motor_duty_cap = 0.75F;
    set.counts_per_rev = 1440;
    set.gear_ratio = 2;
    set.velocity_cutoff = 25;
    set.encoder_invert = true;
    std::array<uint8_t, al::kClosedLoopParamsBytes + 1> buf{};
    const size_t n = al::encodeClosedLoopParams(set, buf.data(), buf.size());
    REQUIRE(n == 64);
    constexpr std::array<uint8_t, 7> address{0x02, 0x81, 3, 0x78, 0x56, 0x34, 0x12};
    CHECK(std::equal(address.begin(), address.end(), buf.begin()));
    CHECK(buf[n - 1] == 2);
    al::ClosedLoopParams got;
    REQUIRE(al::decodeClosedLoopParams(buf.data(), n, got));
    CHECK(got == set);
    CHECK_FALSE(al::decodeClosedLoopParams(buf.data(), n - 1, got));
    CHECK_FALSE(al::decodeClosedLoopParams(buf.data(), n + 1, got));
    auto bad = buf;
    bad[n - 1] = 0xFE;
    CHECK_FALSE(al::decodeClosedLoopParams(bad.data(), n, got));
    bad = buf;
    bad[2] = 16;
    CHECK_FALSE(al::decodeClosedLoopParams(bad.data(), n, got));
    bad = buf;
    bad[9] = 0x80;
    bad[10] = 0x7F; // positive infinity in vel.kp
    CHECK_FALSE(al::decodeClosedLoopParams(bad.data(), n, got));
    CHECK(got == set);
    set.gear_ratio = std::numeric_limits<float>::quiet_NaN();
    CHECK(al::encodeClosedLoopParams(set, buf.data(), buf.size()) == 0);

    REQUIRE(al::encodeClosedLoopAddress(set.address, buf.data(), buf.size()) == address.size());
    CHECK(std::equal(address.begin(), address.end(), buf.begin()));
    al::ClosedLoopAddress echoed;
    CHECK(al::decodeClosedLoopAddress(buf.data(), address.size(), echoed));
    CHECK(echoed == set.address);
    CHECK_FALSE(al::decodeClosedLoopAddress(buf.data(), address.size() + 1, echoed));
    buf[0] = 0;
    buf[1] = 0;
    CHECK_FALSE(al::decodeClosedLoopAddress(buf.data(), address.size(), echoed));
    CHECK(echoed == set.address);
    CHECK(al::msg::kSetClosedLoopParamsResponse == 0x85);
    CHECK(al::msg::kResetIntegratorsResponse == 0x86);
}

TEST_CASE("Aux session: CONFIGURE response")
{
    al::ConfigureResponse s;
    s.epoch = 4;
    s.count = 3;
    s.results[1] = al::ConfigResult::FrequencyConflict;
    std::array<uint8_t, 32> buf{};
    const size_t n = al::encodeConfigureResponse(s, buf.data(), buf.size());
    REQUIRE(n == 6);
    al::ConfigureResponse got;
    REQUIRE(al::decodeConfigureResponse(buf.data(), n, got));
    CHECK(got.epoch == 4);
    CHECK(got.results[1] == al::ConfigResult::FrequencyConflict);
    CHECK_FALSE(got.accepted());
    got.results[1] = al::ConfigResult::Ok;
    CHECK(got.accepted());

    CHECK_FALSE(al::decodeConfigureResponse(buf.data(), n - 1, got));
    auto bad = buf;
    bad[4] = 10; // not a result
    CHECK_FALSE(al::decodeConfigureResponse(bad.data(), n, got));
    bad = buf;
    bad[2] = 0;
    CHECK_FALSE(al::decodeConfigureResponse(bad.data(), 3, got));
    s.results[0] = static_cast<al::ConfigResult>(10);
    CHECK(al::encodeConfigureResponse(s, buf.data(), buf.size()) == 0);
}

TEST_CASE("Aux session: START")
{
    std::array<uint8_t, 4> buf{};
    REQUIRE(al::encodeStartRequest({0x0102}, buf.data(), buf.size()) == 2);
    CHECK(buf[0] == 0x02);
    CHECK(buf[1] == 0x01);
    al::StartRequest q;
    REQUIRE(al::decodeStartRequest(buf.data(), 2, q));
    CHECK(q.epoch == 0x0102);
    CHECK_FALSE(al::decodeStartRequest(buf.data(), 3, q));
    CHECK(al::encodeStartRequest({0}, buf.data(), buf.size()) == 0);
    const std::array<uint8_t, 2> zero{};
    CHECK_FALSE(al::decodeStartRequest(zero.data(), 2, q));

    REQUIRE(al::encodeStartResponse({7, al::StartResult::EpochMismatch}, buf.data(), buf.size()) == 3);
    al::StartResponse s;
    REQUIRE(al::decodeStartResponse(buf.data(), 3, s));
    CHECK(s.epoch == 7);
    CHECK(s.result == al::StartResult::EpochMismatch);
    buf[2] = 3;
    CHECK_FALSE(al::decodeStartResponse(buf.data(), 3, s));
    CHECK_FALSE(al::decodeStartResponse(buf.data(), 2, s));
}

TEST_CASE("Aux session: COUNTERS and UNSUPPORTED")
{
    al::Counters c;
    c.cyclic_good = 1;
    c.cyclic_crc_errors = 2;
    c.cyclic_header_errors = 3;
    c.cyclic_epoch_mismatches = 4;
    c.mailbox_good = 5;
    c.mailbox_errors = 6;
    c.mailbox_duplicates = 7;
    c.watchdog_trips = 0xFFFFFFFF;
    std::array<uint8_t, al::kCountersBytes> buf{};
    REQUIRE(al::encodeCounters(c, buf.data(), buf.size()) == al::kCountersBytes);
    CHECK(al::encodeCounters(c, buf.data(), buf.size() - 1) == 0);
    al::Counters got;
    REQUIRE(al::decodeCounters(buf.data(), buf.size(), got));
    CHECK(got.cyclic_header_errors == 3);
    CHECK(got.mailbox_duplicates == 7);
    CHECK(got.watchdog_trips == 0xFFFFFFFF);
    CHECK_FALSE(al::decodeCounters(buf.data(), buf.size() - 1, got));

    uint8_t id = 0;
    REQUIRE(al::encodeUnsupported(0x42, buf.data(), buf.size()) == 1);
    REQUIRE(al::decodeUnsupported(buf.data(), 1, id));
    CHECK(id == 0x42);
    CHECK_FALSE(al::decodeUnsupported(buf.data(), 2, id));
    CHECK_FALSE(al::decodeUnsupported(buf.data(), 0, id));
}

TEST_CASE("Aux session: a CONFIGURE travels through the mailbox stream")
{
    // Session messages ride the mailbox endpoint unchanged.
    std::array<uint8_t, al::kMaxConfigureBytes> body{};
    const size_t n = al::encodeConfigureRequest(sampleConfigure(), body.data(), body.size());
    al::MailboxEndpoint node;
    al::MailboxEndpoint aux;
    REQUIRE(node.send(al::msg::kConfigureRequest, body.data(), n));
    for (int i = 0; i < 20 && !aux.hasMessage(); ++i) {
        aux.incoming(node.outgoing());
        node.incoming(aux.outgoing());
    }
    REQUIRE(aux.hasMessage());
    CHECK(aux.messageId() == al::msg::kConfigureRequest);
    al::ConfigureRequest got;
    REQUIRE(al::decodeConfigureRequest(aux.message(), aux.messageBytes(), got));
    CHECK(al::layoutOf(got).commandPayloadBytes() == 7 + 2 + 4);
}

TEST_CASE("Aux session: REJECTED")
{
    std::array<uint8_t, 4> buf{};
    REQUIRE(al::encodeRejected({al::msg::kConfigureRequest, al::RejectReason::WrongState}, buf.data(), buf.size()) ==
            2);
    al::Rejected got;
    REQUIRE(al::decodeRejected(buf.data(), 2, got));
    CHECK(got.request_id == al::msg::kConfigureRequest);
    CHECK(got.reason == al::RejectReason::WrongState);
    CHECK_FALSE(al::decodeRejected(buf.data(), 1, got));
    CHECK_FALSE(al::decodeRejected(buf.data(), 3, got));
    buf[1] = 3;
    CHECK_FALSE(al::decodeRejected(buf.data(), 2, got));
    buf[1] = 0;
    CHECK_FALSE(al::decodeRejected(buf.data(), 2, got));
    CHECK(al::encodeRejected({1, static_cast<al::RejectReason>(0)}, buf.data(), buf.size()) == 0);
    CHECK(al::encodeRejected({1, al::RejectReason::Malformed}, buf.data(), 1) == 0);
    CHECK(al::msg::kRejected == 0xFE);
    CHECK(al::kRequestStallExchanges > 2 * al::kMailboxWindow);
}

namespace {

/// Feed random bodies to a decoder; whatever it accepts must encode back to
/// exactly the same bytes.
template <typename T, typename Decode, typename Encode>
void fuzzBody(uint32_t seed, size_t max_len, Decode decode, Encode encode)
{
    std::vector<uint8_t> buf(max_len + 1);
    std::vector<uint8_t> again(al::kMaxMessageBytes);
    uint32_t lcg = seed;
    for (int round = 0; round < 5000; ++round) {
        const size_t len = static_cast<size_t>(round) % (max_len + 1);
        for (auto &b : buf) {
            lcg = lcg * 1664525U + 1013904223U;
            // Small values, so counts and enums are often in range.
            b = static_cast<uint8_t>((lcg >> 24U) % ((round % 3) == 0 ? 256U : 4U));
        }
        T value{};
        if (decode(buf.data(), len, value)) {
            const size_t n = encode(value, again.data(), again.size());
            REQUIRE(n == len);
            CHECK(std::equal(again.begin(), again.begin() + static_cast<long>(n), buf.begin()));
        }
    }
}

} // namespace

TEST_CASE("Aux session: random bodies decode only as bodies that re-encode exactly")
{
    fuzzBody<al::Hello>(1, 120, al::decodeHello, al::encodeHello);
    fuzzBody<al::ConfigureRequest>(2, 60, al::decodeConfigureRequest, al::encodeConfigureRequest);
    fuzzBody<al::ConfigureResponse>(3, 20, al::decodeConfigureResponse, al::encodeConfigureResponse);
    fuzzBody<al::StartRequest>(4, 4, al::decodeStartRequest, al::encodeStartRequest);
    fuzzBody<al::StartResponse>(5, 5, al::decodeStartResponse, al::encodeStartResponse);
    fuzzBody<al::Counters>(6, 40, al::decodeCounters, al::encodeCounters);
    fuzzBody<al::Rejected>(7, 3, al::decodeRejected, al::encodeRejected);
}
