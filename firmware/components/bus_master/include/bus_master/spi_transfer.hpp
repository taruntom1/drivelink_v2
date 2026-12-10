#pragma once

#include <cstdint>
#include <memory>
#include <optional>

namespace bus_master {

inline std::optional<int64_t> spiEdgeTime(uint32_t before, uint32_t after, uint32_t edge_us,
                                          int64_t queued_at, int64_t now_us)
{
    // A transfer pending for a full timestamp wrap cannot be matched.
    if (after - before != 1U || now_us < queued_at || now_us - queued_at > UINT32_MAX) {
        return std::nullopt;
    }
    const uint32_t age_us = static_cast<uint32_t>(now_us) - edge_us;
    const int64_t start_us = now_us - age_us;
    return start_us >= queued_at ? std::optional{start_us} : std::nullopt;
}

/// A driver can still own the descriptor and DMA buffers after a failed
/// drain or removal. Abandon the slot in that case, until device reset.
template <typename Slot, typename Drain, typename Remove>
bool retireSpiDevice(std::unique_ptr<Slot> &slot, bool pending, Drain drain, Remove remove)
{
    if ((!pending || drain()) && remove()) {
        return true;
    }
    (void)slot.release();
    return false;
}

} // namespace bus_master
