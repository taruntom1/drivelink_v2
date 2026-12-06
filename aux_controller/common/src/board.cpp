#include "drivelink/aux_common/board.hpp"

namespace drivelink::aux_common {

namespace {

/// The most transport pins a board may reserve.
constexpr size_t kMaxTransportPins = 8;

namespace fn = link::pin_function;

/// The functions each peripheral kind can serve. DIR is a plain output and
/// nothing else is: GPIO serves only DIR, and DIR comes only from GPIO.
uint8_t kindFunctions(link::PeripheralKind kind)
{
    switch (kind) {
    case link::PeripheralKind::Gpio:
        return fn::kMotorDir;
    case link::PeripheralKind::Timer:
        return fn::kMotorPwm | fn::kServoPwm | fn::kEncoderA | fn::kEncoderB;
    case link::PeripheralKind::Mcpwm:
    case link::PeripheralKind::Ledc:
        return fn::kMotorPwm | fn::kServoPwm;
    case link::PeripheralKind::Pcnt:
        return fn::kEncoderA | fn::kEncoderB;
    }
    return 0;
}

bool capabilityValid(const link::Capability &cap)
{
    if (cap.functions == 0U || !link::isPeripheralKind(static_cast<uint8_t>(cap.peripheral))) {
        return false;
    }
    if ((cap.functions & ~kindFunctions(cap.peripheral)) != 0U) {
        return false;
    }
    // A fixed unit names its channel too: "any channel" exists only with
    // "any unit" (a pin matrix), or the channel can't be told apart.
    return cap.peripheral == link::PeripheralKind::Gpio || cap.unit == link::kAnyUnit ||
           cap.channel != link::kAnyUnit;
}

bool countedTwice(std::span<const uint8_t> pins, size_t index)
{
    for (size_t j = 0; j < index; ++j) {
        if (pins[j] == pins[index]) {
            return true;
        }
    }
    return false;
}

} // namespace

bool isReservedPin(const Board &board, uint8_t pin)
{
    for (const uint8_t p : board.transport_pins) {
        if (p == pin) {
            return true;
        }
    }
    for (const uint8_t p : board.strap_pins) {
        if (p == pin) {
            return true;
        }
    }
    return board.driver_enable_pin != kNoPin && board.driver_enable_pin == pin;
}

const link::PinEntry *findPin(const Board &board, uint8_t pin)
{
    for (const link::PinEntry &entry : board.pins) {
        if (entry.code == pin) {
            return &entry;
        }
    }
    return nullptr;
}

const PeripheralPool *findPool(const Board &board, link::PeripheralKind kind)
{
    for (const PeripheralPool &pool : board.pools) {
        if (pool.kind == kind) {
            return &pool;
        }
    }
    return nullptr;
}

uint8_t nodeId(const Board &board, uint8_t strap_levels)
{
    const auto mask = static_cast<uint8_t>((1U << board.strap_pins.size()) - 1U);
    return static_cast<uint8_t>(board.node_id_base + (strap_levels & mask));
}

BoardError checkBoard(const Board &board)
{
    if (board.max_channels == 0U || board.max_channels > link::kMaxChannels) {
        return BoardError::MaxChannels;
    }
    if (board.strap_pins.size() > kMaxStraps) {
        return BoardError::Straps;
    }
    const unsigned highest = board.node_id_base + ((1U << board.strap_pins.size()) - 1U);
    if (board.transport == link::Transport::I2c) {
        if (board.node_id_base < kI2cAddressMin || highest > kI2cAddressMax) {
            return BoardError::NodeId;
        }
    } else if (highest > 0xFFU) {
        return BoardError::NodeId;
    }
    if (board.pins.size() > link::kMaxPins) {
        return BoardError::PinCount;
    }
    for (size_t i = 0; i < board.pins.size(); ++i) {
        for (size_t j = 0; j < i; ++j) {
            if (board.pins[j].code == board.pins[i].code) {
                return BoardError::DuplicatePin;
            }
        }
    }

    // Reserved pins: none listed, none reserved twice.
    if (board.transport_pins.size() > kMaxTransportPins) {
        return BoardError::ReservedPin;
    }
    std::array<uint8_t, kMaxTransportPins + kMaxStraps + 1> reserved{};
    size_t reserved_count = 0;
    for (const uint8_t p : board.transport_pins) {
        reserved[reserved_count++] = p;
    }
    for (const uint8_t p : board.strap_pins) {
        reserved[reserved_count++] = p;
    }
    if (board.driver_enable_pin != kNoPin) {
        reserved[reserved_count++] = board.driver_enable_pin;
    }
    const std::span<const uint8_t> reserved_pins(reserved.data(), reserved_count);
    for (size_t i = 0; i < reserved_pins.size(); ++i) {
        if (countedTwice(reserved_pins, i) || findPin(board, reserved_pins[i]) != nullptr) {
            return BoardError::ReservedPin;
        }
    }

    for (const link::PinEntry &entry : board.pins) {
        if ((entry.flags & ~link::pin_flag::kKnown) != 0U) {
            return BoardError::PinFlags;
        }
        if (entry.capability_count == 0U || entry.capability_count > link::kMaxCapabilities) {
            return BoardError::Capability;
        }
        for (size_t c = 0; c < entry.capability_count; ++c) {
            if (!capabilityValid(entry.capabilities[c])) {
                return BoardError::Capability;
            }
        }
    }

    if (board.pools.size() > kMaxPools) {
        return BoardError::Pools;
    }
    for (size_t i = 0; i < board.pools.size(); ++i) {
        const link::PeripheralKind kind = board.pools[i].kind;
        if (!link::isPeripheralKind(static_cast<uint8_t>(kind)) || kind == link::PeripheralKind::Gpio) {
            return BoardError::Pools;
        }
        for (size_t j = 0; j < i; ++j) {
            if (board.pools[j].kind == kind) {
                return BoardError::Pools;
            }
        }
    }
    // Every "any" unit has a pool, and a kind is either pooled or fixed, so
    // the same hardware is never handed out both ways.
    for (const link::PinEntry &entry : board.pins) {
        for (size_t c = 0; c < entry.capability_count; ++c) {
            const link::Capability &cap = entry.capabilities[c];
            if (cap.peripheral == link::PeripheralKind::Gpio) {
                continue;
            }
            const PeripheralPool *pool = findPool(board, cap.peripheral);
            if (cap.unit == link::kAnyUnit && (pool == nullptr || pool->units == 0U)) {
                return BoardError::MissingPool;
            }
            if (cap.unit != link::kAnyUnit && pool != nullptr) {
                return BoardError::MixedUnits;
            }
        }
    }

    const Limits &l = board.limits;
    if (l.motor_freq_min_hz > l.motor_freq_max_hz || l.servo_freq_min_hz > l.servo_freq_max_hz ||
        l.control_min_hz > l.control_max_hz) {
        return BoardError::Limits;
    }
    return BoardError::None;
}

} // namespace drivelink::aux_common
