#pragma once

#include <cstddef>
#include <cstdint>

namespace stm32_boot {

struct MemoryRange {
    uint32_t start;
    uint32_t end;  // Exclusive upper bound.
};

bool isValidAppVectorTable(
    uint32_t initial_sp,
    uint32_t reset_pc,
    const MemoryRange* ram_ranges,
    size_t ram_range_count,
    uint32_t app_flash_start,
    uint32_t app_flash_end);

}  // namespace stm32_boot
