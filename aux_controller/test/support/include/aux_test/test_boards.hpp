#pragma once

/// Two test boards shaped like the real targets: "stm" with fixed timer
/// units (an STM32 on SPI), "esp" with pools behind "any" units (an ESP32-S3
/// on I2C with two address straps).

#include <array>
#include <cstdint>
#include <initializer_list>

#include "drivelink/aux_common/board.hpp"

namespace aux_test {

using namespace drivelink::aux_common;
namespace link = drivelink::protocol::aux_link;
namespace fn = link::pin_function;

constexpr link::Capability cap(uint8_t functions, link::PeripheralKind kind, uint8_t unit, uint8_t channel)
{
    return {functions, kind, unit, channel};
}

constexpr link::PinEntry pin(uint8_t code, uint8_t flags, std::initializer_list<link::Capability> caps)
{
    link::PinEntry entry{};
    entry.code = code;
    entry.flags = flags;
    for (const link::Capability &c : caps) {
        entry.capabilities[entry.capability_count++] = c;
    }
    return entry;
}

constexpr uint8_t kPwm = fn::kMotorPwm | fn::kServoPwm;
constexpr auto kTimer = link::PeripheralKind::Timer;
constexpr auto kGpio = link::PeripheralKind::Gpio;
constexpr auto kAny = link::kAnyUnit;

// STM32-like: PA0/PA1 TIM2 ch1/ch2 (PWM or encoder), PA2 TIM2 ch3 (PWM),
// PA6/PA7 TIM3 ch1/ch2, PA8/PA9 TIM1 ch1/ch2, PA15 TIM2 ch1 unsafe at reset,
// PB0/PB1 DIR, PA10 TIM1 ch1 too (an alternative pin for that channel).
inline constexpr std::array kStmPins{
    pin(0x00, 0, {cap(kPwm | fn::kEncoderA, kTimer, 2, 1)}),
    pin(0x01, 0, {cap(kPwm | fn::kEncoderB, kTimer, 2, 2)}),
    pin(0x02, 0, {cap(kPwm, kTimer, 2, 3)}),
    pin(0x06, 0, {cap(kPwm | fn::kEncoderA, kTimer, 3, 1)}),
    pin(0x07, 0, {cap(kPwm | fn::kEncoderB, kTimer, 3, 2)}),
    pin(0x08, 0, {cap(kPwm, kTimer, 1, 1)}),
    pin(0x09, 0, {cap(kPwm, kTimer, 1, 2)}),
    pin(0x0A, 0, {cap(kPwm, kTimer, 1, 1)}),
    pin(0x0F, link::pin_flag::kUnsafeAtReset,
        {cap(fn::kMotorPwm | fn::kEncoderA, kTimer, 2, 1), cap(fn::kMotorDir, kGpio, kAny, kAny)}),
    pin(0x10, 0, {cap(fn::kMotorDir, kGpio, kAny, kAny)}),
    pin(0x11, 0, {cap(fn::kMotorDir, kGpio, kAny, kAny)}),
};
inline constexpr std::array<uint8_t, 4> kStmTransport{0x1C, 0x1D, 0x1E, 0x1F};

inline Board stmBoard()
{
    Board b;
    b.transport = link::Transport::Spi;
    b.node_id_base = 2;
    b.transport_pins = kStmTransport;
    b.driver_enable_pin = 0x20;
    b.pins = kStmPins;
    b.max_channels = 8;
    b.limits = {1000, 40000, 40, 400, 1000, 125, 1000};
    return b;
}

// ESP32-like: GPIO 1..7 can each be MCPWM (motor), LEDC (servo), PCNT
// (encoder) or DIR; GPIO 7 is unsafe at reset. 3 MCPWM, 4 LEDC on 2 timers,
// 2 PCNT units.
constexpr link::PinEntry espPin(uint8_t code, uint8_t flags = 0)
{
    return pin(code, flags,
               {cap(fn::kMotorPwm, link::PeripheralKind::Mcpwm, kAny, kAny),
                cap(fn::kServoPwm, link::PeripheralKind::Ledc, kAny, kAny),
                cap(fn::kEncoderA | fn::kEncoderB, link::PeripheralKind::Pcnt, kAny, kAny),
                cap(fn::kMotorDir, kGpio, kAny, kAny)});
}

inline constexpr std::array kEspPins{espPin(1), espPin(2), espPin(3), espPin(4),
                                     espPin(5), espPin(6), espPin(7, link::pin_flag::kUnsafeAtReset)};
inline constexpr std::array<uint8_t, 2> kEspTransport{8, 9};
inline constexpr std::array<uint8_t, 2> kEspStraps{40, 41};
inline constexpr std::array kEspPools{
    PeripheralPool{link::PeripheralKind::Mcpwm, 3, 0},
    PeripheralPool{link::PeripheralKind::Ledc, 4, 2},
    PeripheralPool{link::PeripheralKind::Pcnt, 2, 0},
};

inline Board espBoard()
{
    Board b;
    b.transport = link::Transport::I2c;
    b.node_id_base = 0x20;
    b.strap_pins = kEspStraps;
    b.transport_pins = kEspTransport;
    b.driver_enable_pin = 10;
    b.pins = kEspPins;
    b.pools = kEspPools;
    b.max_channels = 16;
    b.limits = {1000, 40000, 40, 400, 1000, 125, 1000};
    return b;
}

inline link::ChannelConfig motor(uint8_t pwm, uint8_t dir, uint32_t freq = 20000)
{
    link::ChannelConfig c;
    c.cls = link::ChannelClass::Motor;
    c.motor = {pwm, dir, freq};
    return c;
}

inline link::ChannelConfig encoder(uint8_t a, uint8_t b, uint16_t glitch_ns = 0)
{
    link::ChannelConfig c;
    c.cls = link::ChannelClass::Encoder;
    c.encoder = {a, b, false, glitch_ns};
    return c;
}

inline link::ChannelConfig closedLoop(uint8_t pwm, uint8_t dir, uint8_t a, uint8_t b, uint16_t hz = 1000,
                                     link::Telemetry telemetry = link::Telemetry::Basic)
{
    auto c = motor(pwm, dir);
    c.cls = link::ChannelClass::ClosedLoop;
    c.encoder = {a, b, false, 0};
    c.control_hz = hz;
    c.telemetry = telemetry;
    return c;
}

inline link::ClosedLoopParams closedLoopParams(uint16_t epoch = 1, uint8_t channel = 0, uint32_t token = 1)
{
    link::ClosedLoopParams p;
    p.address = {epoch, channel, token};
    p.vel.kp = 0.5F;
    p.pos.kp = 1.0F;
    p.duty_limit = 1.0F;
    p.velocity_limit = 10.0F;
    p.motor_duty_cap = 1.0F;
    p.counts_per_rev = 1000.0F;
    p.gear_ratio = 1.0F;
    return p;
}

inline link::ChannelConfig servo(uint8_t pwm, uint16_t freq = 50)
{
    link::ChannelConfig c;
    c.cls = link::ChannelClass::Servo;
    c.servo = {pwm, freq};
    return c;
}

inline link::ConfigureRequest request(std::initializer_list<link::ChannelConfig> channels, uint16_t epoch = 1,
                                      uint16_t timeout_ms = 20)
{
    link::ConfigureRequest r;
    r.timeout_ms = timeout_ms;
    r.epoch = epoch;
    for (const link::ChannelConfig &c : channels) {
        r.channels[r.count++] = c;
    }
    return r;
}

} // namespace aux_test
