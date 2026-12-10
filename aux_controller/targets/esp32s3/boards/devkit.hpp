#pragma once

/// Board files for an ESP32-S3 devkit (N16R8 module) used as an aux, wired
/// like DriveLink's bench: SPI on GPIO 10-13, I2C on GPIO 4/5. Both boards
/// keep both buses' pins out of the pin table, so one devkit can sit on both
/// buses at once and be reflashed to switch.
///
/// - `devkitSpi()`: SPI slave on SPI2's IOMUX pins (CS 10, MOSI 11, SCLK 12,
///   MISO 13), mode 0, node id 0 (DriveLink's first CS slot).
/// - `devkitI2c()`: I2C0 slave on SDA 4 / SCL 5 at 400 kHz, address 0x28
///   plus two straps (GPIO 15 adds 1, GPIO 16 adds 2): 0x28..0x2B.
///
/// Both: the motor drivers' enable on GPIO 14 (high enables). It floats
/// until the HAL drives it low at boot, so the motor driver board needs a
/// pull-down on it (design §6.2). The pin table
/// is the S3 devkit's module pins (hwcaps/defs/boards/esp32s3_devkit.yaml)
/// less the transport, strap and enable pins, the RGB LED pins 38 and 48,
/// and GPIO 15/16 (kept for the straps on both boards). Strapping pins 0, 3,
/// 45 and 46 are unsafe at reset: CONFIGURE refuses outputs on them. Every
/// pin serves every function through the GPIO matrix (MCPWM motor PWM, LEDC
/// servo PWM, PCNT encoder, GPIO DIR) from the pools the firmware's HALs
/// manage: 6 MCPWM operators, 8 LEDC channels on 4 timers, 4 PCNT units.

#include <array>
#include <cstdint>

#include "aux_s3/s3_board.hpp"
#include "drivelink/aux_common/board.hpp"

namespace aux_s3::devkit {

namespace link = drivelink::protocol::aux_link;
namespace fn = link::pin_function;
using drivelink::aux_common::PeripheralPool;

constexpr link::PinEntry pin(uint8_t code, uint8_t flags = 0)
{
    link::PinEntry entry{};
    entry.code = code;
    entry.flags = flags;
    entry.capabilities[0] = {fn::kMotorPwm, link::PeripheralKind::Mcpwm, link::kAnyUnit, link::kAnyUnit};
    entry.capabilities[1] = {fn::kServoPwm, link::PeripheralKind::Ledc, link::kAnyUnit, link::kAnyUnit};
    entry.capabilities[2] = {fn::kEncoderA | fn::kEncoderB, link::PeripheralKind::Pcnt, link::kAnyUnit,
                             link::kAnyUnit};
    entry.capabilities[3] = {fn::kMotorDir, link::PeripheralKind::Gpio, link::kAnyUnit, link::kAnyUnit};
    entry.capability_count = 4;
    return entry;
}

inline constexpr uint8_t kUnsafe = link::pin_flag::kUnsafeAtReset;

inline constexpr std::array kPins{
    pin(0, kUnsafe), pin(1), pin(2), pin(3, kUnsafe), pin(6),  pin(7),  pin(8),          pin(9),          pin(17),
    pin(18),         pin(21), pin(39), pin(40),       pin(41), pin(42), pin(45, kUnsafe), pin(46, kUnsafe), pin(47),
};

inline constexpr std::array kPools{
    PeripheralPool{link::PeripheralKind::Mcpwm, 6, 0},
    PeripheralPool{link::PeripheralKind::Ledc, 8, 4},
    PeripheralPool{link::PeripheralKind::Pcnt, 4, 0},
};

/// motor_hal: 5..100 kHz (DriveLink's range; a 10 MHz timer leaves 100 duty
/// steps at 100 kHz). servo_hal: 50..333 Hz. PCNT glitch filter: up to 1023
/// APB cycles of 12.5 ns.
inline constexpr drivelink::aux_common::Limits kLimits{5000, 100000, 50, 333, 12787, 125, 1000};

inline constexpr uint8_t kDriverEnablePin = 14;
inline constexpr std::array<uint8_t, 4> kSpiPins{10, 11, 12, 13};
inline constexpr std::array<uint8_t, 2> kI2cPins{4, 5};
inline constexpr std::array<uint8_t, 2> kI2cStraps{15, 16};
inline constexpr uint8_t kI2cAddressBase = 0x28;

inline drivelink::aux_common::Board baseBoard()
{
    drivelink::aux_common::Board b;
    b.driver_enable_pin = kDriverEnablePin;
    b.pins = kPins;
    b.pools = kPools;
    b.max_channels = static_cast<uint8_t>(link::kMaxChannels);
    b.limits = kLimits;
    return b;
}

inline S3Board devkitSpi()
{
    S3Board s;
    s.name = "devkit-spi";
    s.board = baseBoard();
    s.board.transport = link::Transport::Spi;
    s.board.node_id_base = 0;
    s.board.transport_pins = kSpiPins;
    s.spi = {kSpiPins[0], kSpiPins[1], kSpiPins[2], kSpiPins[3], 0};
    return s;
}

inline S3Board devkitI2c()
{
    S3Board s;
    s.name = "devkit-i2c";
    s.board = baseBoard();
    s.board.transport = link::Transport::I2c;
    s.board.node_id_base = kI2cAddressBase;
    s.board.strap_pins = kI2cStraps;
    s.board.transport_pins = kI2cPins;
    s.i2c = {kI2cPins[0], kI2cPins[1], 0, 400000};
    return s;
}

} // namespace aux_s3::devkit
