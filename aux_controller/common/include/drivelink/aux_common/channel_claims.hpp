#pragma once

#include <array>
#include <span>

#include "drivelink/hwcaps/checker.hpp"
#include "drivelink/protocol/aux_link/session.hpp"

namespace drivelink::aux_common {

namespace link = drivelink::protocol::aux_link;

/// The pins and units a CONFIGURE record claims, in HAL pin order.
struct ChannelClaims {
    std::array<hwcaps::PinClaimRequest, 4> pins{};
    size_t count = 0;

    std::span<const hwcaps::PinClaimRequest> view() const { return std::span{pins}.first(count); }
};

inline ChannelClaims claimsForChannel(const link::ChannelConfig &cfg)
{
    namespace hw = drivelink::hwcaps;
    using F = hw::PinFunction;
    using C = link::ChannelClass;
    ChannelClaims claims;
    if (cfg.cls == C::Motor || cfg.cls == C::ClosedLoop) {
        claims.pins[claims.count++] = {
            .pin = cfg.motor.pwm_pin, .fn = F::MotorPwm, .unit = cfg.motor.unit, .frequency_hz = cfg.motor.pwm_freq_hz};
        claims.pins[claims.count++] = {.pin = cfg.motor.dir_pin, .fn = F::GpioOut};
    }
    if (cfg.cls == C::Encoder || cfg.cls == C::ClosedLoop) {
        claims.pins[claims.count++] = {.pin = cfg.encoder.pin_a, .fn = F::EncoderA, .group = 1, .unit = cfg.encoder.unit};
        claims.pins[claims.count++] = {.pin = cfg.encoder.pin_b, .fn = F::EncoderB, .group = 1, .unit = cfg.encoder.unit};
    }
    if (cfg.cls == C::Servo) {
        claims.pins[claims.count++] = {.pin = cfg.servo.pwm_pin, .fn = F::ServoPwm, .unit = cfg.servo.unit,
                                      .sub_unit = cfg.servo.ledc_timer, .frequency_hz = cfg.servo.pwm_freq_hz};
    }
    return claims;
}

inline link::ConfigResult checkChannel(hwcaps::LayoutChecker &checker, uint8_t index, const ChannelClaims &claims,
                                       std::span<hwcaps::ResolvedPin> resolved = {})
{
    using K = hwcaps::ConflictKind;
    using R = link::ConfigResult;
    if (claims.count == 0) {
        return R::UnknownClass;
    }
    for (const auto &pin : claims.view()) {
        if (pin.pin == hwcaps::kNoPin) {
            return R::NoSuchPin;
        }
    }
    switch (checker.check({index, claims.view()}, resolved).conflict) {
    case K::None: return R::Ok;
    case K::NoSuchPin: return R::NoSuchPin;
    case K::PinReserved:
    case K::PinConflict: return R::PinConflict;
    case K::UnsafeAtReset: return R::UnsafePin;
    case K::InputOnly:
    case K::PinFunction:
    case K::UnitPinMismatch:
    case K::GroupMismatch: return R::PinFunction;
    case K::UnitBusy:
    case K::ChannelConflict:
    case K::PoolExhausted: return R::PeripheralBusy;
    case K::FrequencyConflict: return R::FrequencyConflict;
    case K::TooManyClaims:
    case K::CsLimit: return R::TooManyChannels;
    case K::InvalidUnit:
    case K::UnitRequired: return R::OutOfRange;
    }
    return R::OutOfRange;
}

} // namespace drivelink::aux_common
