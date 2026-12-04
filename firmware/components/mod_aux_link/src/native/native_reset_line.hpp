#pragma once

// Native builds only: the fake behind mod_aux_link/reset_line.hpp, for the
// tests (and vdev). It records each open line's state by pin.

#include <cstdint>

namespace mod_aux_link::native {

enum class ResetLineState : uint8_t {
    Closed,   ///< never opened, or its owner is gone
    Released, ///< open, high-Z
    Held,     ///< open, driven low
};

ResetLineState resetLine(uint8_t pin);

/// The next openResetLine() fails (once).
void failNextResetLine();

} // namespace mod_aux_link::native
