#include "drivelink/aux_common/configure_check.hpp"

#include <algorithm>

#include "drivelink/aux_common/channel_claims.hpp"

namespace drivelink::aux_common {
namespace {

using link::ChannelClass;
using link::ConfigResult;

bool inLimits(const Limits &limits, const link::ChannelConfig &cfg)
{
    const bool motor_freq_ok = cfg.motor.pwm_freq_hz >= limits.motor_freq_min_hz &&
                               cfg.motor.pwm_freq_hz <= limits.motor_freq_max_hz && cfg.motor.pwm_freq_hz != 0U;
    switch (cfg.cls) {
    case ChannelClass::Motor:
        return motor_freq_ok;
    case ChannelClass::Servo:
        return cfg.servo.pwm_freq_hz >= limits.servo_freq_min_hz && cfg.servo.pwm_freq_hz <= limits.servo_freq_max_hz &&
               cfg.servo.pwm_freq_hz != 0U;
    case ChannelClass::Encoder:
        return cfg.encoder.glitch_ns <= limits.glitch_max_ns;
    case ChannelClass::ClosedLoop:
        return motor_freq_ok && cfg.encoder.glitch_ns <= limits.glitch_max_ns && cfg.control_hz != 0U &&
               cfg.control_hz >= limits.control_min_hz && cfg.control_hz <= limits.control_max_hz;
    }
    return false;
}

ConfigResult checkRecord(const Board &board, uint8_t index, const link::ChannelConfig &cfg,
                         hwcaps::LayoutChecker &checker, ResolvedChannel &out)
{
    if (index >= board.max_channels) {
        return ConfigResult::TooManyChannels;
    }
    if (cfg.cls == ChannelClass::ClosedLoop && board.limits.control_max_hz == 0U) {
        return ConfigResult::UnknownClass;
    }
    const ChannelClaims claims = claimsForChannel(cfg);
    if (claims.view().empty()) {
        return ConfigResult::UnknownClass;
    }
    if (!inLimits(board.limits, cfg)) {
        return ConfigResult::OutOfRange;
    }
    const auto result = checkChannel(checker, index, claims, out.pins);
    if (result == ConfigResult::Ok) {
        out.config = cfg;
        checker.commit();
    }
    return result;
}

} // namespace

link::Layout Plan::layout() const
{
    link::Layout layout;
    for (size_t i = 0; i < count; ++i) {
        const auto &cfg = channels[i].config;
        layout.add(cfg.cls, cfg.cls == ChannelClass::ClosedLoop ? cfg.telemetry : link::Telemetry::Basic);
    }
    return layout;
}

link::ConfigureResponse checkConfigure(const Board &board, const link::ConfigureRequest &request, Plan &plan,
                                        hwcaps::LayoutChecker &checker)
{
    link::ConfigureResponse response;
    response.epoch = request.epoch;
    response.count = request.count;
    plan.epoch = request.epoch;
    plan.timeout_ms = request.timeout_ms;
    plan.count = request.count;

    checker.reset(*board.hardware, {.require_explicit_units = true});
    const size_t count = std::min<size_t>(request.count, link::kMaxChannels);
    for (size_t i = 0; i < count; ++i) {
        plan.channels[i] = {};
        response.results[i] = checkRecord(board, static_cast<uint8_t>(i), request.channels[i], checker, plan.channels[i]);
    }
    return response;
}

void checkFrameLimits(const link::ConfigureRequest &request, const FrameLimits &limits,
                      link::ConfigureResponse &response)
{
    size_t command = link::kEmptyCyclicFrameBytes;
    size_t state = link::kEmptyCyclicFrameBytes;
    bool over = false;
    const size_t count = request.count <= link::kMaxChannels ? request.count : link::kMaxChannels;
    for (size_t i = 0; i < count; ++i) {
        const auto &cfg = request.channels[i];
        command += link::commandFieldBytes(cfg.cls);
        state += link::stateFieldBytes(cfg.cls, cfg.telemetry);
        over = over || command > limits.command_bytes || state > limits.state_bytes;
        if (over && response.results[i] == ConfigResult::Ok) {
            response.results[i] = ConfigResult::TooManyChannels;
        }
    }
}

} // namespace drivelink::aux_common
