#pragma once

/// The board description an aux target builds from its board file (design
/// §5.7, §7): the transport, the node id and its address straps, the pins the
/// board reserves, the pin table HELLO reports, the peripheral pools behind
/// "any" units, and the hardware limits CONFIGURE is checked against.

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

#include "drivelink/protocol/aux_link/channels.hpp"
#include "drivelink/protocol/aux_link/session.hpp"

namespace drivelink::aux_common {

namespace link = drivelink::protocol::aux_link;

/// No pin (an optional pin the board does not have).
inline constexpr uint8_t kNoPin = 0xFF;
/// Most address strap pins a board may declare.
inline constexpr size_t kMaxStraps = 3;
/// One pool per peripheral kind at most.
inline constexpr size_t kMaxPools = 5;

/// The units behind capabilities whose unit is link::kAnyUnit (a peripheral
/// routed through a pin matrix, ESP32). CONFIGURE takes one unit per channel
/// (an encoder one for both pins).
struct PeripheralPool {
    link::PeripheralKind kind = link::PeripheralKind::Gpio;
    uint8_t units = 0;
    /// How many different PWM frequencies the pool's units can run at once
    /// (LEDC: its timers). 0: each unit runs at its own frequency.
    uint8_t frequencies = 0;
};

/// What the hardware can do; CONFIGURE answers OutOfRange outside it.
struct Limits {
    uint32_t motor_freq_min_hz = 0;
    uint32_t motor_freq_max_hz = 0;
    uint16_t servo_freq_min_hz = 0;
    uint16_t servo_freq_max_hz = 0;
    uint16_t glitch_max_ns = 0;
    uint16_t control_min_hz = 0;
    uint16_t control_max_hz = 0; ///< zero if the target has no control timer
};

struct Board {
    link::Transport transport = link::Transport::Spi;
    /// The node id with every strap low. Each strap read high adds its
    /// weight: strap i adds 1 << i.
    uint8_t node_id_base = 0;
    std::span<const uint8_t> strap_pins;
    /// The transport's own pins: never in the pin table.
    std::span<const uint8_t> transport_pins;
    /// The motor drivers' enable output, or kNoPin.
    uint8_t driver_enable_pin = kNoPin;
    /// The pins DriveLink may pick, as HELLO reports them.
    std::span<const link::PinEntry> pins;
    std::span<const PeripheralPool> pools;
    uint8_t max_channels = 0;
    Limits limits;
};

/// What checkBoard() finds wrong, in the order it checks.
enum class BoardError : uint8_t {
    None = 0,
    MaxChannels,    ///< 0 or more than link::kMaxChannels
    Straps,         ///< more than kMaxStraps
    NodeId,         ///< a strap combination gives an id the transport can't use
    PinCount,       ///< more pins than link::kMaxPins
    DuplicatePin,   ///< a pin listed twice
    ReservedPin,    ///< a transport, strap or enable pin listed, reserved twice, or more
                    ///< than 8 transport pins
    PinFlags,       ///< reserved pin flag bits
    Capability,     ///< no capabilities, too many, an empty function mask, an unknown
                    ///< peripheral, a function its peripheral kind can't serve (GPIO only
                    ///< DIR; timer PWM or encoder; MCPWM and LEDC PWM; PCNT encoder), or a
                    ///< fixed unit with "any" channel
    Pools,          ///< more than kMaxPools, a GPIO or unknown kind, or two of one kind
    MissingPool,    ///< an "any" unit of a kind with no pool (or a pool of 0 units)
    MixedUnits,     ///< a fixed unit of a kind that has a pool
    Limits,         ///< a minimum above its maximum
    FrameLimits,    ///< LinkSlave::init() only: a SlaveIdentity frame limit below the empty
                    ///< frame (13) or above the link's longest frame (77 command, 141 state)
};

/// Check a board description; a target checks its board at boot (and its
/// tests at build time) and refuses to start the link on an error.
BoardError checkBoard(const Board &board);

/// The node id for the strap pins' levels (bit i: strap i read high).
uint8_t nodeId(const Board &board, uint8_t strap_levels);

/// The lowest and highest 7-bit I2C address an aux may use (the others are
/// reserved by the I2C specification). Keeping off the STM32 ROM
/// bootloader's address (design §5.7) is the F411 board file's job (Phase 9).
inline constexpr uint8_t kI2cAddressMin = 0x08;
inline constexpr uint8_t kI2cAddressMax = 0x77;

/// True if `pin` is one the board reserves (transport, strap, enable).
bool isReservedPin(const Board &board, uint8_t pin);

/// The pin table entry for `pin`, or null.
const link::PinEntry *findPin(const Board &board, uint8_t pin);

/// The pool for `kind`, or null.
const PeripheralPool *findPool(const Board &board, link::PeripheralKind kind);

} // namespace drivelink::aux_common
