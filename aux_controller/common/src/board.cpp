#include "drivelink/aux_common/board.hpp"

#include <array>

#include "drivelink/hwcaps/pin_set.hpp"

namespace drivelink::aux_common {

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

    const auto transport = board.transport == link::Transport::I2c ? hwcaps::LinkTransport::I2cSlave
                                                                  : hwcaps::LinkTransport::SpiSlave;
    if (board.hardware == nullptr || board.hardware->mcu == nullptr || board.hardware->link_transport != transport) {
        return BoardError::Hardware;
    }
    hwcaps::PinSet reserved;
    const auto addReserved = [&](uint8_t pin) {
        if (reserved.contains(pin) || hwcaps::findPin(*board.hardware->mcu, pin) == nullptr ||
            hwcaps::isModulePinAllowed(*board.hardware, pin)) {
            return false;
        }
        reserved.insert(pin);
        return true;
    };
    for (const uint8_t pin : board.transport_pins) {
        if (!addReserved(pin)) {
            return BoardError::ReservedPin;
        }
    }
    for (const uint8_t pin : board.strap_pins) {
        if (!addReserved(pin)) {
            return BoardError::ReservedPin;
        }
    }
    if (board.driver_enable_pin != kNoPin && !addReserved(board.driver_enable_pin)) {
        return BoardError::ReservedPin;
    }
    const Limits &limits = board.limits;
    if (limits.motor_freq_min_hz > limits.motor_freq_max_hz ||
        limits.servo_freq_min_hz > limits.servo_freq_max_hz || limits.control_min_hz > limits.control_max_hz) {
        return BoardError::Limits;
    }
    return BoardError::None;
}

} // namespace drivelink::aux_common
