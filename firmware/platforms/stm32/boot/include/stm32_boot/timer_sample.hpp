#pragma once

#include <cstdint>

namespace stm32_boot {

// If an update is pending, count is sampled after the unhandled wrap.
constexpr int64_t extendedTimerUs(uint32_t wraps, uint16_t count, bool update_pending)
{
    return ((static_cast<int64_t>(wraps) + (update_pending ? 1 : 0)) << 16) + count;
}

} // namespace stm32_boot
