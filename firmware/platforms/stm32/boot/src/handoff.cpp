#include "stm32_boot/handoff.hpp"

namespace stm32_boot {
namespace {

uint32_t crc32UpdateWord(uint32_t crc, uint32_t word) {
    for (int byte_idx = 0; byte_idx < 4; ++byte_idx) {
        uint8_t b = static_cast<uint8_t>((word >> (byte_idx * 8)) & 0xFFu);
        crc ^= b;
        for (int bit = 0; bit < 8; ++bit) {
            uint32_t mask = (crc & 1u) ? 0xEDB88320u : 0u;
            crc = (crc >> 1u) ^ mask;
        }
    }
    return crc;
}

uint32_t minSizeForVersion(uint32_t version) {
    if (version == 0u) {
        return 0u;
    }
    return kHandoffV1Size;
}

}  // namespace

uint32_t computeHandoffCrc32(const HandoffBlock& block, uint32_t size_bytes) {
    const auto* words = reinterpret_cast<const uint32_t*>(&block);
    const uint32_t word_count = size_bytes / 4u;
    uint32_t crc = 0xFFFFFFFFu;
    for (uint32_t i = 0; i < word_count; ++i) {
        // Skip the crc32 field itself (word index 3).
        if (i == 3u) {
            continue;
        }
        crc = crc32UpdateWord(crc, words[i]);
    }
    return crc ^ 0xFFFFFFFFu;
}

void refreshHandoffCrc(HandoffBlock& block) {
    block.crc32 = computeHandoffCrc32(block, block.size);
}

void initEmptyHandoff(HandoffBlock& block, uint32_t reset_flags) {
    auto* words = reinterpret_cast<uint32_t*>(&block);
    constexpr size_t total_words = sizeof(HandoffBlock) / sizeof(uint32_t);
    for (size_t i = 0; i < total_words; ++i) {
        words[i] = 0u;
    }
    block.magic = kHandoffMagic;
    block.version = kHandoffCurrentVersion;
    block.size = kHandoffV1Size;
    block.reset_flags = reset_flags;
    refreshHandoffCrc(block);
}

bool validateHandoff(const HandoffBlock& block) {
    if (block.magic != kHandoffMagic || block.version == 0u) {
        return false;
    }
    if ((block.size % 4u) != 0u || block.size > kHandoffMaxSize) {
        return false;
    }
    const uint32_t min_size = minSizeForVersion(block.version);
    if (min_size == 0u || block.size < min_size) {
        return false;
    }
    if (block.version == kHandoffCurrentVersion && block.size != kHandoffV1Size) {
        return false;
    }
    return computeHandoffCrc32(block, block.size) == block.crc32;
}

bool decodeHandoff(const HandoffBlock& raw, HandoffBlock& out) {
    if (!validateHandoff(raw)) {
        return false;
    }
    initEmptyHandoff(out, raw.reset_flags);
    const auto* src_words = reinterpret_cast<const uint32_t*>(&raw);
    auto* dst_words = reinterpret_cast<uint32_t*>(&out);
    const uint32_t copy_bytes = raw.size < kHandoffMaxSize ? raw.size : kHandoffMaxSize;
    const uint32_t copy_words = copy_bytes / 4u;
    for (uint32_t i = 0; i < copy_words; ++i) {
        dst_words[i] = src_words[i];
    }
    return true;
}

bool isDfuRequested(const HandoffBlock& block) {
    return validateHandoff(block) && block.dfu_request == kDfuRequestMagic;
}

void setDfuRequest(HandoffBlock& block) {
    if (!validateHandoff(block)) {
        initEmptyHandoff(block, 0u);
    }
    block.dfu_request = kDfuRequestMagic;
    refreshHandoffCrc(block);
}

void clearDfuRequest(HandoffBlock& block) {
    if (!validateHandoff(block)) {
        initEmptyHandoff(block, 0u);
        return;
    }
    block.dfu_request = 0u;
    refreshHandoffCrc(block);
}

bool countStartupFailure(HandoffBlock& block, bool crash_reset) {
    if (block.size < kHandoffStartupSize) {
        return false;
    }
    if (!crash_reset) {
        block.early_failures = 0;
    } else if (block.early_pending != 0 && block.early_failures < kEarlyFailureLimit) {
        ++block.early_failures;
    }
    block.early_pending = 0;
    refreshHandoffCrc(block);
    return block.early_failures >= kEarlyFailureLimit;
}

void markStartupPending(HandoffBlock& block) {
    if (block.version == kHandoffCurrentVersion) {
        // Keep the v1 prefix readable by the M6 loader. Extend CRC coverage.
        block.version = 2;
        block.size = kHandoffStartupSize;
    }
    block.early_pending = 1;
    refreshHandoffCrc(block);
}

void markStartupHealthy(HandoffBlock& block) {
    if (block.size >= kHandoffStartupSize) {
        block.early_pending = 0;
        block.early_failures = 0;
        refreshHandoffCrc(block);
    }
}

void setResetFlags(HandoffBlock& block, uint32_t reset_flags) {
    if (!validateHandoff(block)) {
        initEmptyHandoff(block, reset_flags);
        return;
    }
    block.reset_flags = reset_flags;
    refreshHandoffCrc(block);
}

void recordCrash(HandoffBlock& block, const CrashInfo& info) {
    if (!validateHandoff(block)) {
        initEmptyHandoff(block, 0u);
    }
    block.crash_valid = 1u;
    block.crash_reason = static_cast<uint32_t>(info.reason);
    block.crash_pc = info.pc;
    block.crash_lr = info.lr;
    block.crash_psr = info.psr;
    block.crash_cfsr = info.cfsr;
    block.crash_hfsr = info.hfsr;
    block.crash_mmfar = info.mmfar;
    block.crash_bfar = info.bfar;
    block.crash_sp = info.sp;
    block.crash_extra = info.extra;
    refreshHandoffCrc(block);
}

bool readCrash(const HandoffBlock& block, CrashInfo& out) {
    if (!validateHandoff(block) || block.crash_valid != 1u ||
        block.crash_reason == static_cast<uint32_t>(CrashReason::None)) {
        return false;
    }
    out.reason = static_cast<CrashReason>(block.crash_reason);
    out.pc = block.crash_pc;
    out.lr = block.crash_lr;
    out.psr = block.crash_psr;
    out.cfsr = block.crash_cfsr;
    out.hfsr = block.crash_hfsr;
    out.mmfar = block.crash_mmfar;
    out.bfar = block.crash_bfar;
    out.sp = block.crash_sp;
    out.extra = block.crash_extra;
    return true;
}

void clearCrash(HandoffBlock& block) {
    if (!validateHandoff(block)) {
        initEmptyHandoff(block, 0u);
        return;
    }
    block.crash_valid = 0u;
    block.crash_reason = static_cast<uint32_t>(CrashReason::None);
    block.crash_pc = 0u;
    block.crash_lr = 0u;
    block.crash_psr = 0u;
    block.crash_cfsr = 0u;
    block.crash_hfsr = 0u;
    block.crash_mmfar = 0u;
    block.crash_bfar = 0u;
    block.crash_sp = 0u;
    block.crash_extra = 0u;
    refreshHandoffCrc(block);
}

void copyHandoffFromVolatile(const volatile HandoffBlock& src, HandoffBlock& dst) {
    const volatile uint32_t* src_words = reinterpret_cast<const volatile uint32_t*>(&src);
    uint32_t* dst_words = reinterpret_cast<uint32_t*>(&dst);
    constexpr size_t total_words = sizeof(HandoffBlock) / sizeof(uint32_t);
    for (size_t i = 0; i < total_words; ++i) {
        dst_words[i] = src_words[i];
    }
}

}  // namespace stm32_boot
