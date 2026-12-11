#pragma once

#include <array>
#include <cstdint>
#include <initializer_list>

#include "drivelink/aux_common/configure_check.hpp"

namespace aux_test {

using namespace drivelink::aux_common;
namespace link = drivelink::protocol::aux_link;
namespace hw = drivelink::hwcaps;

/// Fixed timer mappings used by the native STM32 fixture.
template <uint8_t Unit, uint8_t Channel>
inline constexpr std::array kTimerPin{
    hw::PinAltFunc{hw::PinFunction::MotorPwm, hw::PeripheralKind::Timer, Unit, Channel},
    hw::PinAltFunc{hw::PinFunction::ServoPwm, hw::PeripheralKind::Timer, Unit, Channel},
    hw::PinAltFunc{hw::PinFunction::EncoderA, hw::PeripheralKind::Timer, Unit, Channel},
    hw::PinAltFunc{hw::PinFunction::EncoderB, hw::PeripheralKind::Timer, Unit, Channel},
};

inline constexpr std::array kStmPins{
    hw::PinDesc{0x00, "PA0", 0, kTimerPin<2, 1>}, hw::PinDesc{0x01, "PA1", 0, kTimerPin<2, 2>},
    hw::PinDesc{0x02, "PA2", 0, kTimerPin<2, 3>}, hw::PinDesc{0x06, "PA6", 0, kTimerPin<3, 1>},
    hw::PinDesc{0x07, "PA7", 0, kTimerPin<3, 2>}, hw::PinDesc{0x08, "PA8", 0, kTimerPin<1, 1>},
    hw::PinDesc{0x09, "PA9", 0, kTimerPin<1, 2>}, hw::PinDesc{0x0A, "PA10", 0, kTimerPin<1, 1>},
    hw::PinDesc{0x0F, "PA15", hw::pin_flag::kUnsafeAtReset, kTimerPin<2, 1>},
    hw::PinDesc{0x10}, hw::PinDesc{0x11},
    hw::PinDesc{0x1C, "", hw::pin_flag::kReserved}, hw::PinDesc{0x1D, "", hw::pin_flag::kReserved},
    hw::PinDesc{0x1E, "", hw::pin_flag::kReserved}, hw::PinDesc{0x1F, "", hw::pin_flag::kReserved},
    hw::PinDesc{0x20, "", hw::pin_flag::kReserved}, hw::PinDesc{0x30, "", hw::pin_flag::kReserved},
    hw::PinDesc{0x31, "", hw::pin_flag::kReserved},
};
inline constexpr std::array<uint8_t, 4> kStmTransport{0x1C, 0x1D, 0x1E, 0x1F};
inline constexpr hw::Mcu kStmMcu{.kind = hw::McuKind::Stm32f411, .pins = kStmPins};
inline constexpr hw::Board kStmBoard{.id = static_cast<hw::BoardId>(0xF001), .mcu = &kStmMcu,
                                     .link_transport = hw::LinkTransport::SpiSlave, .hash = 0x11112222};

inline constexpr std::array<uint8_t, 2> kEspTransport{50, 51};
inline constexpr std::array<uint8_t, 2> kEspStraps{54, 55};
inline constexpr std::array kEspPins = [] {
    std::array<hw::PinDesc, 55> pins{};
    for (uint8_t pin = 1; pin <= 48; ++pin) {
        pins[pin - 1U] = {pin, "", pin == 7 || pin == 48 ? hw::pin_flag::kUnsafeAtReset : hw::pin_flag::kNone};
    }
    for (uint8_t pin = 50; pin <= 56; ++pin) {
        pins[pin - 2U] = {pin, "", hw::pin_flag::kReserved};
    }
    return pins;
}();
inline constexpr std::array kEspPools{
    hw::PeripheralPool{hw::PeripheralKind::Mcpwm, 0, 6},
    hw::PeripheralPool{hw::PeripheralKind::Ledc, 0, 8, 0, 4},
    hw::PeripheralPool{hw::PeripheralKind::Pcnt, 0, 4},
};
inline constexpr hw::Mcu kEspMcu{
    .kind = hw::McuKind::Esp32s3, .gpio_matrix = true, .pins = kEspPins, .pools = kEspPools};
inline constexpr hw::Board kEspI2cBoard{.id = static_cast<hw::BoardId>(0xF002), .mcu = &kEspMcu,
                                       .link_transport = hw::LinkTransport::I2cSlave, .hash = 0x22223333};
inline constexpr hw::Board kEspSpiBoard{.id = static_cast<hw::BoardId>(0xF003), .mcu = &kEspMcu,
                                       .link_transport = hw::LinkTransport::SpiSlave, .hash = 0x22224444};

inline constexpr auto kLargePins = [] {
    auto pins = kEspPins;
    pins[6].flags = hw::pin_flag::kNone;
    return pins;
}();
inline constexpr hw::Mcu kLargeMcu{
    .kind = hw::McuKind::Esp32s3, .gpio_matrix = true, .pins = kLargePins, .pools = kEspPools};
inline constexpr hw::Board kLargeSpiBoard{.id = static_cast<hw::BoardId>(0xF004), .mcu = &kLargeMcu,
                                         .link_transport = hw::LinkTransport::SpiSlave, .hash = 0x33334444};
inline constexpr hw::Board kLargeI2cBoard{.id = static_cast<hw::BoardId>(0xF005), .mcu = &kLargeMcu,
                                         .link_transport = hw::LinkTransport::I2cSlave, .hash = 0x33335555};

inline const hw::Board *findTestBoard(hw::BoardId id)
{
    for (const hw::Board *board : {&kStmBoard, &kEspI2cBoard, &kEspSpiBoard}) {
        if (board->id == id) {
            return board;
        }
    }
    return nullptr;
}

inline Board stmBoard()
{
    Board b;
    b.transport = link::Transport::Spi;
    b.node_id_base = 2;
    b.transport_pins = kStmTransport;
    b.driver_enable_pin = 0x20;
    b.hardware = &kStmBoard;
    b.max_channels = 8;
    b.limits = {1000, 40000, 40, 400, 1000, 125, 1000};
    return b;
}

inline Board espBoard(link::Transport transport = link::Transport::I2c)
{
    Board b;
    b.transport = transport;
    b.node_id_base = transport == link::Transport::Spi ? 1 : 0x20;
    if (transport == link::Transport::I2c) {
        b.strap_pins = kEspStraps;
    }
    b.transport_pins = kEspTransport;
    b.driver_enable_pin = 56;
    b.hardware = transport == link::Transport::I2c ? &kEspI2cBoard : &kEspSpiBoard;
    b.max_channels = 16;
    b.limits = {1000, 40000, 40, 400, 1000, 125, 1000};
    return b;
}

inline Board largeBoard(link::Transport transport)
{
    Board board = espBoard(transport);
    board.node_id_base = transport == link::Transport::Spi ? 1 : 0x28;
    board.hardware = transport == link::Transport::Spi ? &kLargeSpiBoard : &kLargeI2cBoard;
    return board;
}

inline link::ConfigureResponse checkConfigure(const Board &board, const link::ConfigureRequest &request, Plan &plan)
{
    hw::LayoutChecker checker;
    return drivelink::aux_common::checkConfigure(board, request, plan, checker);
}

inline link::ChannelConfig motor(uint8_t pwm, uint8_t dir, uint32_t freq = 20000, uint8_t unit = 0)
{
    link::ChannelConfig c;
    c.cls = link::ChannelClass::Motor;
    c.motor = {pwm, dir, freq, unit};
    return c;
}

inline link::ChannelConfig encoder(uint8_t a, uint8_t b, uint16_t glitch_ns = 0, uint8_t unit = 0)
{
    link::ChannelConfig c;
    c.cls = link::ChannelClass::Encoder;
    c.encoder = {a, b, false, glitch_ns, unit};
    return c;
}

inline link::ChannelConfig closedLoop(uint8_t pwm, uint8_t dir, uint8_t a, uint8_t b, uint16_t hz = 1000,
                                     link::Telemetry telemetry = link::Telemetry::Basic, uint8_t motor_unit = 0,
                                     uint8_t encoder_unit = 0)
{
    auto c = motor(pwm, dir, 20000, motor_unit);
    c.cls = link::ChannelClass::ClosedLoop;
    c.encoder = {a, b, false, 0, encoder_unit};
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

inline link::ChannelConfig servo(uint8_t pwm, uint16_t freq = 50, uint8_t unit = 0, uint8_t timer = 0)
{
    link::ChannelConfig c;
    c.cls = link::ChannelClass::Servo;
    c.servo = {pwm, freq, unit, timer};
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
