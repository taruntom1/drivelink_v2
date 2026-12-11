#include "stm32_boot/app_vector.hpp"

namespace stm32_boot {

bool isValidAppVectorTable(
    uint32_t initial_sp,
    uint32_t reset_pc,
    const MemoryRange* ram_ranges,
    size_t ram_range_count,
    uint32_t app_flash_start,
    uint32_t app_flash_end) {
    if (ram_ranges == nullptr || ram_range_count == 0u) {
        return false;
    }
    if (initial_sp == 0xFFFFFFFFu || reset_pc == 0xFFFFFFFFu) {
        return false;
    }
    // AAPCS requires 8-byte stack alignment; SP points past the stack bottom.
    if ((initial_sp & 0x7u) != 0u) {
        return false;
    }
    bool sp_in_ram = false;
    for (size_t i = 0; i < ram_range_count; ++i) {
        if (initial_sp > ram_ranges[i].start && initial_sp <= ram_ranges[i].end) {
            sp_in_ram = true;
            break;
        }
    }
    if (!sp_in_ram) {
        return false;
    }
    // Cortex-M Thumb reset vectors must have bit 0 set.
    if ((reset_pc & 0x1u) == 0u) {
        return false;
    }
    const uint32_t pc_addr = reset_pc & ~0x1u;
    return pc_addr >= app_flash_start && pc_addr < app_flash_end;
}

}  // namespace stm32_boot
