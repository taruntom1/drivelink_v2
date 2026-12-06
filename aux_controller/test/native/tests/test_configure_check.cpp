#include "doctest.h"

#include "drivelink/aux_common/configure_check.hpp"
#include "aux_test/test_boards.hpp"

using namespace aux_test;
using link::ConfigResult;

namespace {

link::ConfigureResponse check(const Board &board, const link::ConfigureRequest &req, Plan &plan)
{
    REQUIRE(checkBoard(board) == BoardError::None);
    return checkConfigure(board, req, plan);
}

link::ConfigureResponse check(const Board &board, const link::ConfigureRequest &req)
{
    Plan plan;
    return check(board, req, plan);
}

ConfigResult only(const Board &board, const link::ChannelConfig &c)
{
    return check(board, request({c})).results[0];
}

} // namespace

TEST_CASE("configure: the node part")
{
    link::ConfigureRequest r = request({motor(0x08, 0x10)});
    CHECK(configureNodeValid(r));
    r.timeout_ms = 0;
    CHECK_FALSE(configureNodeValid(r));
    r.timeout_ms = 1000;
    CHECK(configureNodeValid(r));
    r.timeout_ms = 1001;
    CHECK_FALSE(configureNodeValid(r));
}

TEST_CASE("configure: closed-loop records take both motor and encoder resources")
{
    auto closed = motor(0x08, 0x10);
    closed.cls = link::ChannelClass::ClosedLoop;
    closed.encoder = {0x00, 0x01, false, 1000};
    closed.control_hz = 1000;
    closed.telemetry = link::Telemetry::Full;
    auto req = request({closed, motor(0x08, 0x10)});
    Board board = stmBoard();
    board.limits.control_min_hz = 0;
    board.limits.control_max_hz = 0;
    auto response = check(board, req);
    CHECK(response.results[0] == ConfigResult::UnknownClass);
    CHECK(response.results[1] == ConfigResult::Ok);

    Plan plan;
    response = check(stmBoard(), req, plan);
    CHECK(response.results[0] == ConfigResult::Ok);
    CHECK(response.results[1] == ConfigResult::PinConflict);
    CHECK(plan.channels[0].pins[0].unit == 1);
    CHECK(plan.channels[0].pins[2].unit == 2);
    CHECK(plan.channels[0].pins[3].unit == 2);

    auto rollback = req;
    rollback.channels[0].encoder.pin_b = closed.motor.dir_pin;
    response = check(stmBoard(), rollback);
    CHECK(response.results[0] == ConfigResult::PinConflict);
    CHECK(response.results[1] == ConfigResult::Ok);
    rollback = request({encoder(0x00, 0x01), closed, motor(0x08, 0x10)});
    CHECK(check(stmBoard(), rollback).results[1] == ConfigResult::PinConflict);
    req.channels[0].control_hz = 124;
    CHECK(check(stmBoard(), req).results[0] == ConfigResult::OutOfRange);
    req.channels[0].control_hz = 1001;
    CHECK(check(stmBoard(), req).results[0] == ConfigResult::OutOfRange);

    response.results[0] = ConfigResult::Ok; // frame sizing is independent of pin validation
    response.results[1] = ConfigResult::Ok;
    checkFrameLimits(req, {link::kMaxCommandFrameBytes, 69}, response);
    CHECK(response.results[0] == ConfigResult::TooManyChannels);
    CHECK(response.results[1] == ConfigResult::TooManyChannels);
    CHECK(link::layoutOf(req).stateFrameBytes() == 70);
}

TEST_CASE("configure: an accepted request resolves into a plan")
{
    Plan plan;
    const auto resp = check(stmBoard(),
                            request({motor(0x08, 0x10), encoder(0x00, 0x01), servo(0x06)}, 7, 30), plan);
    REQUIRE(resp.accepted());
    CHECK(resp.epoch == 7);
    CHECK(resp.count == 3);
    CHECK(plan.epoch == 7);
    CHECK(plan.timeout_ms == 30);
    CHECK(plan.count == 3);

    const Resource &pwm = plan.channels[0].pins[0];
    CHECK(pwm.kind == link::PeripheralKind::Timer);
    CHECK(pwm.unit == 1);
    CHECK(pwm.channel == 1);
    CHECK_FALSE(pwm.from_pool);
    CHECK(plan.channels[0].pins[1].kind == link::PeripheralKind::Gpio);
    CHECK(plan.channels[0].config.motor.pwm_freq_hz == 20000);

    CHECK(plan.channels[1].pins[0].unit == 2);
    CHECK(plan.channels[1].pins[0].channel == 1);
    CHECK(plan.channels[1].pins[1].unit == 2);
    CHECK(plan.channels[1].pins[1].channel == 2);

    CHECK(plan.channels[2].pins[0].unit == 3);

    link::Layout expected;
    expected.add(link::ChannelClass::Motor);
    expected.add(link::ChannelClass::Encoder);
    expected.add(link::ChannelClass::Servo);
    CHECK(plan.layout() == expected);
}

TEST_CASE("configure: pins")
{
    const Board b = stmBoard();
    CHECK(only(b, motor(0x1C, 0x10)) == ConfigResult::PinConflict); // transport
    CHECK(only(b, motor(0x08, 0x20)) == ConfigResult::PinConflict); // driver enable
    CHECK(only(b, motor(0x40, 0x10)) == ConfigResult::NoSuchPin);
    CHECK(only(b, motor(0x08, 0x41)) == ConfigResult::NoSuchPin);
    CHECK(only(b, encoder(0x00, 0x00)) == ConfigResult::PinConflict); // twice in one record
    CHECK(only(b, motor(0x0F, 0x10)) == ConfigResult::UnsafePin);     // output on an unsafe pin
    CHECK(only(b, motor(0x08, 0x0F)) == ConfigResult::UnsafePin);     // DIR is an output too
    CHECK(only(b, encoder(0x0F, 0x01)) == ConfigResult::Ok);          // an input may use it
    CHECK(only(b, motor(0x10, 0x11)) == ConfigResult::PinFunction);   // DIR pin as PWM
    CHECK(only(b, motor(0x08, 0x09)) == ConfigResult::PinFunction);   // PWM pin as DIR
    CHECK(only(b, encoder(0x08, 0x09)) == ConfigResult::PinFunction);
    CHECK(only(b, servo(0x10)) == ConfigResult::PinFunction);

    // Used by an earlier record.
    const auto resp = check(b, request({motor(0x08, 0x10), motor(0x09, 0x10), servo(0x08)}));
    CHECK(resp.results[0] == ConfigResult::Ok);
    CHECK(resp.results[1] == ConfigResult::PinConflict);
    CHECK(resp.results[2] == ConfigResult::PinConflict);
    CHECK_FALSE(resp.accepted());
}

TEST_CASE("configure: check order within a record")
{
    const Board b = stmBoard();
    // A reserved pin is a conflict even though it is not in the table either.
    CHECK(only(b, motor(0x1C, 0x40)) == ConfigResult::PinConflict);
    // A missing pin before an unsafe one.
    CHECK(only(b, motor(0x0F, 0x40)) == ConfigResult::NoSuchPin);
    // Unsafe before function, function before range.
    CHECK(only(b, motor(0x0F, 0x08, 1)) == ConfigResult::UnsafePin);
    CHECK(only(b, motor(0x10, 0x11, 1)) == ConfigResult::PinFunction);
}

TEST_CASE("configure: limits")
{
    const Board b = stmBoard();
    CHECK(only(b, motor(0x08, 0x10, 999)) == ConfigResult::OutOfRange);
    CHECK(only(b, motor(0x08, 0x10, 1000)) == ConfigResult::Ok);
    CHECK(only(b, motor(0x08, 0x10, 40001)) == ConfigResult::OutOfRange);
    CHECK(only(b, servo(0x08, 39)) == ConfigResult::OutOfRange);
    CHECK(only(b, servo(0x08, 401)) == ConfigResult::OutOfRange);
    CHECK(only(b, encoder(0x00, 0x01, 1001)) == ConfigResult::OutOfRange);
    CHECK(only(b, encoder(0x00, 0x01, 1000)) == ConfigResult::Ok);
    Board zero = stmBoard();
    zero.limits.motor_freq_min_hz = 0;
    CHECK(only(zero, motor(0x08, 0x10, 0)) == ConfigResult::OutOfRange);
}

TEST_CASE("configure: channel count and classes the board serves")
{
    Board b = stmBoard();
    b.max_channels = 1;
    const auto resp = check(b, request({motor(0x08, 0x10), motor(0x09, 0x11)}));
    CHECK(resp.results[0] == ConfigResult::Ok);
    CHECK(resp.results[1] == ConfigResult::TooManyChannels);

    static constexpr std::array motor_only{pin(0x08, 0, {cap(fn::kMotorPwm, kTimer, 1, 1)}),
                                           pin(0x10, 0, {cap(fn::kMotorDir, kGpio, kAny, kAny)})};
    Board m = stmBoard();
    m.pins = motor_only;
    CHECK(only(m, servo(0x08)) == ConfigResult::UnknownClass);
    CHECK(only(m, encoder(0x08, 0x10)) == ConfigResult::UnknownClass);
    CHECK(only(m, motor(0x08, 0x10)) == ConfigResult::Ok);
}

TEST_CASE("configure: a refused record takes no pin or unit")
{
    const Board b = stmBoard();
    const auto resp = check(b, request({motor(0x08, 0x10, 5), motor(0x08, 0x10)}));
    CHECK(resp.results[0] == ConfigResult::OutOfRange);
    CHECK(resp.results[1] == ConfigResult::Ok);

    // The first takes TIM2 at 20 kHz, the second is refused on frequency
    // after its pins were checked, the third may still use those pins.
    const auto r2 = check(b, request({motor(0x00, 0x10), motor(0x01, 0x11, 30000), motor(0x01, 0x11)}));
    CHECK(r2.results[0] == ConfigResult::Ok);
    CHECK(r2.results[1] == ConfigResult::FrequencyConflict);
    CHECK(r2.results[2] == ConfigResult::Ok);
}

TEST_CASE("configure: channels on a fixed unit share its frequency")
{
    const Board b = stmBoard();
    CHECK(check(b, request({motor(0x00, 0x10), motor(0x01, 0x11)})).accepted());
    // A servo at 50 Hz on TIM2 with a 20 kHz motor.
    const auto resp = check(b, request({motor(0x00, 0x10), servo(0x01)}));
    CHECK(resp.results[1] == ConfigResult::FrequencyConflict);
    // Two servos on TIM2 share 50 Hz; a motor on another timer is free.
    CHECK(check(b, request({servo(0x00), servo(0x02), motor(0x08, 0x10)})).accepted());
}

TEST_CASE("configure: an encoder takes a whole fixed unit, on one unit")
{
    const Board b = stmBoard();
    auto resp = check(b, request({encoder(0x00, 0x01), motor(0x02, 0x10)}));
    CHECK(resp.results[0] == ConfigResult::Ok);
    CHECK(resp.results[1] == ConfigResult::PeripheralBusy); // TIM2 ch3, but TIM2 is the encoder's

    resp = check(b, request({motor(0x02, 0x10), encoder(0x00, 0x01)}));
    CHECK(resp.results[0] == ConfigResult::Ok);
    CHECK(resp.results[1] == ConfigResult::PeripheralBusy); // TIM2 already has a channel

    // A and B on different timers can never share one: a board property.
    CHECK(only(b, encoder(0x00, 0x07)) == ConfigResult::PinFunction);
    CHECK(only(b, encoder(0x0F, 0x07)) == ConfigResult::PinFunction);

    // Two encoders on one timer (PA15 is TIM2 ch1 too): the second is busy.
    resp = check(b, request({encoder(0x0F, 0x01), motor(0x08, 0x10)}));
    REQUIRE(resp.accepted());
    static constexpr std::array two_b{pin(0x00, 0, {cap(fn::kEncoderA, kTimer, 2, 1)}),
                                      pin(0x01, 0, {cap(fn::kEncoderB, kTimer, 2, 2)}),
                                      pin(0x03, 0, {cap(fn::kEncoderA, kTimer, 2, 1)}),
                                      pin(0x04, 0, {cap(fn::kEncoderB, kTimer, 2, 2)})};
    Board two = stmBoard();
    two.pins = two_b;
    resp = check(two, request({encoder(0x00, 0x01), encoder(0x03, 0x04)}));
    CHECK(resp.results[0] == ConfigResult::Ok);
    CHECK(resp.results[1] == ConfigResult::PeripheralBusy);
}

TEST_CASE("configure: a fixed channel is taken once")
{
    const Board b = stmBoard();
    // PA8 and PA10 are both TIM1 ch1: the same frequency still can't share it.
    auto resp = check(b, request({servo(0x08), servo(0x0A)}));
    CHECK(resp.results[0] == ConfigResult::Ok);
    CHECK(resp.results[1] == ConfigResult::PeripheralBusy);
    resp = check(b, request({servo(0x08), servo(0x09)})); // ch2 of the same timer
    CHECK(resp.accepted());
    // A channel taken makes the whole unit unavailable to an encoder.
    resp = check(b, request({servo(0x00), encoder(0x0F, 0x01)}));
    CHECK(resp.results[1] == ConfigResult::PeripheralBusy);
}

TEST_CASE("configure: pools hand out units")
{
    const Board b = espBoard();
    Plan plan;
    auto resp = check(b, request({motor(1, 5), motor(2, 6), motor(3, 4)}), plan);
    REQUIRE(resp.accepted());
    for (uint8_t i = 0; i < 3; ++i) {
        const Resource &r = plan.channels[i].pins[0];
        CHECK(r.kind == link::PeripheralKind::Mcpwm);
        CHECK(r.from_pool);
        CHECK(r.unit == i);
        CHECK(r.freq_slot == kNoUnit); // MCPWM: each unit its own frequency
    }

    // A fourth motor: no MCPWM unit left.
    static constexpr std::array more{espPin(1), espPin(2), espPin(3), espPin(4), espPin(5),
                                     espPin(6), espPin(11), espPin(12)};
    Board big = espBoard();
    big.pins = more;
    resp = check(big, request({motor(1, 2), motor(3, 4), motor(5, 6), motor(11, 12)}));
    CHECK(resp.results[3] == ConfigResult::PeripheralBusy);

    // Encoders: two PCNT units, one per encoder.
    resp = check(big, request({encoder(1, 2), encoder(3, 4), encoder(5, 6)}), plan);
    CHECK(resp.results[0] == ConfigResult::Ok);
    CHECK(resp.results[1] == ConfigResult::Ok);
    CHECK(resp.results[2] == ConfigResult::PeripheralBusy);
    CHECK(plan.channels[1].pins[0].unit == 1);
    CHECK(plan.channels[1].pins[1].unit == 1);
}

TEST_CASE("configure: a pool's frequencies")
{
    static constexpr std::array more{espPin(1), espPin(2), espPin(3), espPin(4), espPin(5)};
    Board b = espBoard();
    b.pins = more;
    Plan plan;
    // LEDC: 4 units on 2 timers. 50, 50 and 100 Hz fit; 200 Hz needs a third.
    auto resp = check(b, request({servo(1, 50), servo(2, 100), servo(3, 50), servo(4, 200)}), plan);
    CHECK(resp.results[0] == ConfigResult::Ok);
    CHECK(resp.results[1] == ConfigResult::Ok);
    CHECK(resp.results[2] == ConfigResult::Ok);
    CHECK(resp.results[3] == ConfigResult::FrequencyConflict);
    CHECK(plan.channels[0].pins[0].freq_slot == 0);
    CHECK(plan.channels[1].pins[0].freq_slot == 1);
    CHECK(plan.channels[2].pins[0].freq_slot == 0);

    // Out of units: busy, even at a shared frequency.
    resp = check(b, request({servo(1), servo(2), servo(3), servo(4), servo(5)}));
    CHECK(resp.results[3] == ConfigResult::Ok);
    CHECK(resp.results[4] == ConfigResult::PeripheralBusy);
}

TEST_CASE("configure: a pin tries its capabilities in table order")
{
    // PA0 can be TIM2 ch1 or TIM5 ch1: a 20 kHz motor holds TIM2, so a
    // 50 Hz servo on PA0's other capability still fits.
    static constexpr std::array pins{
        pin(0x00, 0, {cap(kPwm, kTimer, 2, 1), cap(kPwm, kTimer, 5, 1)}),
        pin(0x01, 0, {cap(kPwm, kTimer, 2, 2)}),
        pin(0x10, 0, {cap(fn::kMotorDir, kGpio, kAny, kAny)}),
    };
    Board b = stmBoard();
    b.pins = pins;
    Plan plan;
    const auto resp = check(b, request({motor(0x01, 0x10), servo(0x00)}), plan);
    REQUIRE(resp.accepted());
    CHECK(plan.channels[1].pins[0].unit == 5);
}

TEST_CASE("configure: frame limits mark the channels past them TooManyChannels")
{
    // Command 13 + 2 + 0 + 4 = 19 bytes, state 13 + 8 = 21.
    const auto req = request({motor(0x06, 0x10), encoder(0x00, 0x01), servo(0x09)});
    Plan plan;
    link::ConfigureResponse resp = check(stmBoard(), req, plan);
    REQUIRE(resp.accepted());

    // No room for an encoder in the state frame.
    checkFrameLimits(req, FrameLimits{link::kMaxCommandFrameBytes, 13}, resp);
    CHECK(resp.results[0] == ConfigResult::Ok); // a motor adds no state bytes
    CHECK(resp.results[1] == ConfigResult::TooManyChannels);
    CHECK(resp.results[2] == ConfigResult::TooManyChannels); // every channel after the first one past
    CHECK_FALSE(resp.accepted());

    // Room for the motor's duty only (13 + 2 bytes): the servo (4 more) is past it.
    resp = check(stmBoard(), req, plan);
    checkFrameLimits(req, FrameLimits{15, link::kMaxStateFrameBytes}, resp);
    CHECK(resp.results[0] == ConfigResult::Ok);
    CHECK(resp.results[1] == ConfigResult::Ok);
    CHECK(resp.results[2] == ConfigResult::TooManyChannels);

    // Exactly at the limits: accepted.
    resp = check(stmBoard(), req, plan);
    checkFrameLimits(req, FrameLimits{19, 21}, resp);
    CHECK(resp.accepted());

    // An earlier, more specific error is kept.
    const auto bad = request({encoder(0x00, 0x01), motor(0x0F, 0x10)});
    resp = check(stmBoard(), bad, plan);
    REQUIRE(resp.results[1] == ConfigResult::UnsafePin);
    checkFrameLimits(bad, FrameLimits{link::kMaxCommandFrameBytes, 13}, resp);
    CHECK(resp.results[0] == ConfigResult::TooManyChannels);
    CHECK(resp.results[1] == ConfigResult::UnsafePin);

    CHECK(frameLimitsValid(FrameLimits{}));
    CHECK(frameLimitsValid(FrameLimits{13, 13}));
    CHECK_FALSE(frameLimitsValid(FrameLimits{12, 13}));
    CHECK_FALSE(frameLimitsValid(FrameLimits{13, link::kMaxStateFrameBytes + 1U}));
}
