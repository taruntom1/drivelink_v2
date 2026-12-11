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

} // namespace

TEST_CASE("configure: the node part")
{
    link::ConfigureRequest r = request({motor(0x08, 0x10, 20000, 1)});
    CHECK(configureNodeValid(r));
    r.timeout_ms = 0;
    CHECK_FALSE(configureNodeValid(r));
    r.timeout_ms = 1000;
    CHECK(configureNodeValid(r));
    r.timeout_ms = 1001;
    CHECK_FALSE(configureNodeValid(r));
}

TEST_CASE("configure: closed loop resolves explicit motor and encoder units")
{
    const auto cfg = closedLoop(0x08, 0x10, 0, 1, 1000, link::Telemetry::Basic, 1, 2);
    Plan plan;
    REQUIRE(check(stmBoard(), request({cfg}), plan).accepted());
    CHECK(plan.channels[0].pins[0].unit == 1);
    CHECK(plan.channels[0].pins[2].unit == 2);
    CHECK(plan.channels[0].pins[3].unit == 2);
    CHECK(plan.channels[0].pins[2].channel == 1);
    CHECK(plan.channels[0].pins[3].channel == 2);
}

TEST_CASE("configure: missing and invalid units are refused")
{
    const auto result = check(espBoard(), request({
        motor(1, 2, 20000, hw::kNoUnit), encoder(3, 4, 0, 4),
        servo(5, 50, 0, hw::kNoUnit), motor(1, 2, 20000, 0)}));
    CHECK(result.results[0] == ConfigResult::OutOfRange);
    CHECK(result.results[1] == ConfigResult::OutOfRange);
    CHECK(result.results[2] == ConfigResult::OutOfRange);
    CHECK(result.results[3] == ConfigResult::Ok);
    CHECK_FALSE(result.accepted());

    CHECK(check(stmBoard(), request({motor(8, 0x10, 20000, 2)})).results[0] == ConfigResult::PinFunction);
}

TEST_CASE("configure: conflicts are scoped to a request and a refused channel takes no resources")
{
    const auto req = request({motor(1, 2, 20000, 1), motor(3, 4, 20000, 1),
                              motor(3, 4, 20000, 2), servo(4, 50, 0, 0)});
    const auto result = check(espBoard(), req);
    CHECK(result.results[0] == ConfigResult::Ok);
    CHECK(result.results[1] == ConfigResult::PeripheralBusy);
    CHECK(result.results[2] == ConfigResult::Ok);
    CHECK(result.results[3] == ConfigResult::PinConflict);
    CHECK(check(espBoard(), request({motor(3, 4, 20000, 1)})).accepted());
}

TEST_CASE("configure: servo channels share an explicit timer at the same frequency")
{
    Plan plan;
    const auto result = check(espBoard(), request({servo(1, 50, 0, 2), servo(2, 70, 1, 2),
                                                  servo(2, 50, 1, 2), servo(3, 70, 2, 3)}), plan);
    CHECK(result.results[0] == ConfigResult::Ok);
    CHECK(result.results[1] == ConfigResult::FrequencyConflict);
    CHECK(result.results[2] == ConfigResult::Ok);
    CHECK(result.results[3] == ConfigResult::Ok);
    CHECK(plan.channels[0].pins[0].sub_unit == 2);
    CHECK(plan.channels[3].pins[0].sub_unit == 3);
}

TEST_CASE("configure: unknown, reserved and unsafe pins and hardware limits")
{
    const auto req = request({motor(0xFE, 1), motor(50, 1), motor(7, 1),
                              servo(2, 401), encoder(3, 4, 1001)});
    const auto result = check(espBoard(), req);
    CHECK(result.results[0] == ConfigResult::NoSuchPin);
    CHECK(result.results[1] == ConfigResult::PinConflict);
    CHECK(result.results[2] == ConfigResult::UnsafePin);
    CHECK(result.results[3] == ConfigResult::OutOfRange);
    CHECK(result.results[4] == ConfigResult::OutOfRange);
}

TEST_CASE("configure: frame limits mark the channels past them TooManyChannels")
{
    // Command 13 + 2 + 0 + 4 = 19 bytes, state 13 + 8 = 21.
    const auto req = request({motor(0x06, 0x10, 20000, 3), encoder(0x00, 0x01, 0, 2), servo(0x09, 50, 1, hw::kNoUnit)});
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
    const auto bad = request({encoder(0x00, 0x01, 0, 2), motor(0x0F, 0x10)});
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
