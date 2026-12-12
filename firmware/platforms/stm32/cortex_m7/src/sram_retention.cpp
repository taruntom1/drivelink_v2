#include "stm32_cm7/sram_retention.hpp"

#include "stm32h7xx.h"

namespace stm32_cm7 {

void writeRetainedWords(
    volatile uint32_t* dst,
    const uint32_t* src,
    size_t word_count,
    volatile uint32_t* ecc_flush_word) {
    for (size_t i = 0; i < word_count; ++i) {
        dst[i] = src[i];
    }
    __DSB();
    for (size_t i = 0; i < word_count; ++i) {
        const volatile uint32_t readback = dst[i];
        (void)readback;
    }
    if (ecc_flush_word != nullptr) {
        // Write-only (never read before writing on POR/BOR uninitialized ECC).
        *ecc_flush_word = 0x5A5AA5A5u;
        __DSB();
        const volatile uint32_t flush_rb = *ecc_flush_word;
        (void)flush_rb;
    }
    __DSB();
    __ISB();
}

void writeHandoffBlock(
    volatile stm32_boot::HandoffBlock& dst,
    const stm32_boot::HandoffBlock& src,
    volatile uint32_t* ecc_flush_word) {
    const auto* src_words = reinterpret_cast<const uint32_t*>(&src);
    auto* dst_words = reinterpret_cast<volatile uint32_t*>(&dst);
    constexpr size_t total_words = sizeof(stm32_boot::HandoffBlock) / sizeof(uint32_t);
    writeRetainedWords(dst_words, src_words, total_words, ecc_flush_word);
}

}  // namespace stm32_cm7
