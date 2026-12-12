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

inline constexpr uint8_t kNoLoop = 0xFFU; ///< a default-layout loop, which runs in no loop

/// One param of a default-layout instance: a descriptor item id and its slot bits.
struct DefaultParam {
    uint16_t id = 0;
    uint32_t value = 0;
};

/// One instance of a main board's factory layout (D-89). The ids are the
/// protocol's (type ids, item ids; hwcaps has no protocol dependency); params
/// not listed keep their descriptor defaults.
struct DefaultInstance {
    uint8_t type_id = 0;
    uint8_t instance = 0;
    uint8_t loop = kNoLoop; ///< the loop instance it runs in; kNoLoop for a loop
    const char *label = "";
    std::span<const DefaultParam> params{};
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
    std::span<const DefaultInstance> default_layout{}; ///< main boards only; loops first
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
