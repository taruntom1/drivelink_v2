#pragma once

/// MCU capability descriptor and pure lookup helpers.

#include <cstdint>
#include <span>

#include "drivelink/hwcaps/gen/registry.hpp"
#include "drivelink/hwcaps/types.hpp"

namespace drivelink::hwcaps {

struct Mcu {
    McuKind kind = McuKind::Unknown;
    const char *part = "";
    uint8_t cores = 1;
    uint32_t flash_kb = 0;
    uint32_t ram_kb = 0;
    bool gpio_matrix = false;
    uint32_t hash = 0;
    std::span<const PinDesc> pins{}; ///< sorted strictly ascending by `code`
    std::span<const PeripheralPool> pools{};
};

/// Binary search `mcu.pins` for `code`; returns nullptr if absent.
const PinDesc *findPin(const Mcu &mcu, uint8_t code) noexcept;

/// Return the pool descriptor for `peripheral` on `mcu`, or nullptr.
const PeripheralPool *findPool(const Mcu &mcu, PeripheralKind peripheral) noexcept;

/// Return the default peripheral kind serving `fn` on `mcu` (None if unsupported).
PeripheralKind defaultPeripheralFor(const Mcu &mcu, PinFunction fn) noexcept;

/// Find the first alternate-function entry on `pin` matching `fn` (and `unit` when `unit != kNoUnit`,
/// and `peripheral` when `peripheral != PeripheralKind::None`).
const PinAltFunc *findAltFunc(const PinDesc &pin, PinFunction fn, uint8_t unit = kNoUnit,
                              PeripheralKind peripheral = PeripheralKind::None) noexcept;

/// True if `pin` on `mcu` can serve `fn` (either via GPIO/matrix pool or fixed AF table).
bool pinSupportsFunction(const Mcu &mcu, const PinDesc &pin, PinFunction fn) noexcept;

} // namespace drivelink::hwcaps
