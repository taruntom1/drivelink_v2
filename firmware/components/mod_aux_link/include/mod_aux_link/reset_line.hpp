#pragma once

/// The seam to an aux's NRST line (design §6.2): one open-drain output per
/// aux, held released. Holding it in reset is for recovery (aux controller
/// Phase 11). The device implementation is in the platform adapters, a native fake in
/// src/native/.

#include <cstdint>
#include <memory>

#include "core_os/types.hpp"

namespace mod_aux_link::hw {

class ResetLine {
public:
    virtual ~ResetLine() = default; ///< leaves the pin released (high-Z)
    /// Drive the line low (`in_reset`) or release it.
    virtual core_os::Err hold(bool in_reset) = 0;
};

/// Claim `pin` as an open-drain output, released. Start only. Null with
/// `err` set if the pin cannot be set up.
std::unique_ptr<ResetLine> openResetLine(uint8_t pin, core_os::Err &err);

} // namespace mod_aux_link::hw
