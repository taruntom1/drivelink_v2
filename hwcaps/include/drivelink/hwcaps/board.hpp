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

/// A flash chip soldered on the board, on a peripheral of the MCU. Its pins
/// are reserved in the overlay.
struct ExternalFlash {
    const char *part = "";
    PeripheralKind bus = PeripheralKind::None; ///< Spi or Octospi
    uint8_t unit = kNoUnit;                    ///< SPI1 = 1, OCTOSPI1 = 1
    uint32_t size_kb = 0;
};

/// One board: an MCU, its pin overlay, its host link and its soldered parts.
/// Generated from `hwcaps/defs/boards/*.yaml` (`gen/boards.hpp`).
struct Board {
    BoardId id = BoardId::Unknown;
    const char *name = ""; ///< human-readable title
    const Mcu *mcu = nullptr;
    LinkTransport link_transport = LinkTransport::None;
    uint8_t link_tx_pin = kNoPin; ///< UART link only
    uint8_t link_rx_pin = kNoPin; ///< UART link only
    uint8_t led_pin = kNoPin;
    uint32_t hash = 0; ///< CRC-32 over the registry, the MCU table and this board
    std::span<const PinOverlay> overlays{}; ///< sorted strictly ascending by `code`
    bool led_active_high = true;
    std::span<const ExternalFlash> external_flash{};
};

/// Find the board overlay for `code`, or nullptr.
const PinOverlay *findOverlay(const Board &board, uint8_t code) noexcept;

/// Combined MCU + board flags for `code` (0 if `code` is not on `board.mcu`).
uint8_t pinFlags(const Board &board, uint8_t code) noexcept;

/// Board label for `code`, or "" if none.
const char *pinLabel(const Board &board, uint8_t code) noexcept;

/// True if `code` exists on `board.mcu` and neither `kReserved` nor `kLinkOnly` is set.
bool isModulePinAllowed(const Board &board, uint8_t code) noexcept;

inline bool usesUartLink(const Board &board) noexcept { return board.link_transport == LinkTransport::Uart; }

/// On UART boards, true if `code` exists and is not reserved (`kLinkOnly` is permitted).
bool isLinkPinAllowed(const Board &board, uint8_t code) noexcept;

} // namespace drivelink::hwcaps
