#pragma once

#include <cstddef>
#include <cstdint>

namespace stm32_boot {

inline constexpr uint32_t kHandoffMagic = 0x444C4837u;  // "DLH7"
inline constexpr uint32_t kHandoffCurrentVersion = 1u;
inline constexpr uint32_t kDfuRequestMagic = 0x524F4D44u;  // "ROMD"

enum class CrashReason : uint32_t {
    None = 0u,
    HardFault = 1u,
    MemManage = 2u,
    BusFault = 3u,
    UsageFault = 4u,
    Watchdog = 5u,
    ClockInitFail = 6u,
    Assert = 7u,
    UnexpectedException = 8u,
};

struct CrashInfo {
    CrashReason reason = CrashReason::None;
    uint32_t pc = 0u;
    uint32_t lr = 0u;
    uint32_t psr = 0u;
    uint32_t cfsr = 0u;
    uint32_t hfsr = 0u;
    uint32_t mmfar = 0u;
    uint32_t bfar = 0u;
    uint32_t sp = 0u;
    uint32_t extra = 0u;
};

// Versioned loader-app handoff block in SRAM4 (first 4 KB, NOLOAD).
// All fields are 32-bit words so both sides write whole words before __DSB() + ECC flush.
struct alignas(4) HandoffBlock {
    uint32_t magic;
    uint32_t version;
    uint32_t size;
    uint32_t crc32;

    // v1 fixed payload (14 words = 56 bytes; v1 total = 18 words = 72 bytes).
    uint32_t dfu_request;
    uint32_t reset_flags;
    uint32_t crash_valid;
    uint32_t crash_reason;
    uint32_t crash_pc;
    uint32_t crash_lr;
    uint32_t crash_psr;
    uint32_t crash_cfsr;
    uint32_t crash_hfsr;
    uint32_t crash_mmfar;
    uint32_t crash_bfar;
    uint32_t crash_sp;
    uint32_t crash_extra;
    uint32_t flags;

    // Reserved for M7/M9 additions (boot count, starved-task name, etc.).
    uint32_t early_pending;
    uint32_t early_failures;
    uint32_t reserved[44];
};

static_assert(sizeof(HandoffBlock) == 256u);
static_assert((sizeof(HandoffBlock) % 4u) == 0u);
static_assert(offsetof(HandoffBlock, dfu_request) == 16u);
static_assert(offsetof(HandoffBlock, reset_flags) == 20u);
static_assert(offsetof(HandoffBlock, crash_valid) == 24u);
static_assert(offsetof(HandoffBlock, early_pending) == 72u);

inline constexpr uint32_t kHandoffV1Size = static_cast<uint32_t>(offsetof(HandoffBlock, early_pending));
inline constexpr uint32_t kHandoffStartupSize = static_cast<uint32_t>(offsetof(HandoffBlock, reserved));
inline constexpr uint32_t kHandoffMaxSize = static_cast<uint32_t>(sizeof(HandoffBlock));

uint32_t computeHandoffCrc32(const HandoffBlock& block, uint32_t size_bytes);
void refreshHandoffCrc(HandoffBlock& block);

void initEmptyHandoff(HandoffBlock& block, uint32_t reset_flags);
bool validateHandoff(const HandoffBlock& block);

// Compute the pre-exception stack pointer from the stacked frame address, EXC_RETURN
// (bit 4 == 0 signals the 26-word extended FPU frame), and stacked xPSR (bit 9 signals
// hardware 8-byte stack alignment padding).
constexpr uint32_t computeUnstackedSp(uint32_t frame_addr, uint32_t exc_return, uint32_t stacked_psr) {
    const uint32_t frame_bytes = ((exc_return & 0x10u) == 0u) ? 104u : 32u;
    const uint32_t align_pad = ((stacked_psr & (1u << 9)) != 0u) ? 4u : 0u;
    return frame_addr + frame_bytes + align_pad;
}

// Validates and copies a v1 or newer block while preserving its version, size,
// and any trailing fields beyond v1 (zeroing bytes after raw.size); returns false if invalid.
bool decodeHandoff(const HandoffBlock& raw, HandoffBlock& out);

bool isDfuRequested(const HandoffBlock& block);
void setDfuRequest(HandoffBlock& block);
void clearDfuRequest(HandoffBlock& block);

inline constexpr uint32_t kEarlyFailureLimit = 3;
bool countStartupFailure(HandoffBlock& block, bool crash_reset);
void markStartupPending(HandoffBlock& block);
void markStartupHealthy(HandoffBlock& block);

void setResetFlags(HandoffBlock& block, uint32_t reset_flags);

void recordCrash(HandoffBlock& block, const CrashInfo& info);
bool readCrash(const HandoffBlock& block, CrashInfo& out);
void clearCrash(HandoffBlock& block);

// Whole-word copy helper to/from volatile SRAM4 handoff storage.
void copyHandoffFromVolatile(const volatile HandoffBlock& src, HandoffBlock& dst);

}  // namespace stm32_boot
