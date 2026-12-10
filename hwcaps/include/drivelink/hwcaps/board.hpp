#pragma once

/// Board capability overlay and helpers.

#include <cstdint>
#include <span>

#include "drivelink/hwcaps/gen/registry.hpp"
#include "drivelink/hwcaps/mcu.hpp"

namespace drivelink::hwcaps {

struct PinOverlay {
    uint8_t code = kNoPin;
    uint8_t flags = pin_flag::kNone;
    const char *label = "";
};

struct Board {
    BoardId id = BoardId::Unknown;
    const char *name = "";
    const Mcu *mcu = nullptr;
    LinkTransport link_transport = LinkTransport::None;
    uint8_t link_tx_pin = kNoPin;
    uint8_t link_rx_pin = kNoPin;
    uint8_t led_pin = kNoPin;
    uint32_t hash = 0;
    std::span<const PinOverlay> overlays{};
};

/// Find the board overlay for `code`, or nullptr.
const PinOverlay *findOverlay(const Board &board, uint8_t code) noexcept;

/// Combined MCU + board flags for `code` (0 if `code` is not on `board.mcu`).
uint8_t pinFlags(const Board &board, uint8_t code) noexcept;

/// Board label for `code`, or "" if none.
const char *pinLabel(const Board &board, uint8_t code) noexcept;

/// True if `code` exists on `board.mcu` and neither `kReserved` nor `kLinkOnly` is set.
bool isModulePinAllowed(const Board &board, uint8_t code) noexcept;

/// True if `code` exists on `board.mcu` and `kReserved` is not set (`kLinkOnly` is permitted).
bool isLinkPinAllowed(const Board &board, uint8_t code) noexcept;

} // namespace drivelink::hwcaps
