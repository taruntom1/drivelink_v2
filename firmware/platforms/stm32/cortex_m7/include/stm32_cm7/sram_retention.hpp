#pragma once

#include <cstddef>
#include <cstdint>

#include "stm32_boot/handoff.hpp"

#define DRIVELINK_DMA_BUFFER __attribute__((section(".dma_bss"), aligned(32)))
#define DRIVELINK_DMA_DATA __attribute__((section(".dma_data"), aligned(32)))
#define DRIVELINK_AXISRAM_BSS __attribute__((section(".axisram_bss"), aligned(8)))
#define DRIVELINK_SRAM4_RETAINED __attribute__((section(".sram4_retained")))
#define DRIVELINK_SRAM4_BDMA __attribute__((section(".sram4_bdma"), aligned(32)))

namespace stm32_cm7 {

// Write whole 32-bit words into SRAM4 and drain the STM32H7 SRAM ECC write
// buffer before a system reset (readback + adjacent flush word write + barriers).
void writeRetainedWords(
    volatile uint32_t* dst,
    const uint32_t* src,
    size_t word_count,
    volatile uint32_t* ecc_flush_word);

void writeHandoffBlock(
    volatile stm32_boot::HandoffBlock& dst,
    const stm32_boot::HandoffBlock& src,
    volatile uint32_t* ecc_flush_word);

}  // namespace stm32_cm7
