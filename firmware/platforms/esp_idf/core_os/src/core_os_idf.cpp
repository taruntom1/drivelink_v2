// ESP-IDF memory and diagnostic sink.

#include "core_os/capture_memory.hpp"
#include "core_os/diag_sink.hpp"
#include "core_os/memory.hpp"
#include "diag.hpp"
#include "esp_heap_caps.h"
#include "esp_psram.h"
#include "sdkconfig.h"

namespace core_os {

// -- Capture memory --------------------------------------------------------------
// PSRAM is caps-alloc only (CONFIG_SPIRAM_USE_CAPS_ALLOC): nothing lands there
// unless asked. A board without PSRAM (CONFIG_SPIRAM_IGNORE_NOTFOUND) has no
// SPIRAM heap and falls back to a small internal ring.

namespace {
bool hasPsram()
{
#if CONFIG_SPIRAM
    return esp_psram_is_initialized() && heap_caps_get_total_size(MALLOC_CAP_SPIRAM) > 0;
#else
    return false; // esp_psram has no driver without CONFIG_SPIRAM
#endif
}
} // namespace

size_t captureCapacity(size_t limit_bytes)
{
    const size_t available = hasPsram() ? heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)
                                        : kCaptureFallbackBytes;
    return available < limit_bytes ? available : limit_bytes;
}

bool captureUsesInternalRam()
{
    return !hasPsram();
}

size_t freeInternalBytes()
{
    return heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
}

void *captureAlloc(size_t bytes)
{
    const uint32_t caps = hasPsram() ? (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) : (MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    return heap_caps_malloc(bytes, caps);
}

void captureFree(void *ring)
{
    heap_caps_free(ring);
}

// -- diag sink -----------------------------------------------------------------

void reportDiag(DiagCode code, Err err, uint32_t arg0, uint32_t arg1, uint8_t instance)
{
    diag::report(code, static_cast<esp_err_t>(err), arg0, arg1, instance);
}

void countDiag(DiagCode code, uint32_t n, uint8_t instance)
{
    diag::count(code, n, instance);
}
void raiseDiag(DiagCode code, uint8_t instance) { diag::raise(code, instance); }
void clearDiag(DiagCode code, uint8_t instance) { diag::clear(code, instance); }
void setDiagTiming(DiagTiming which, uint32_t value)
{
    switch (which) {
        case DiagTiming::CounterPeriodMs: diag::setCounterPeriodMs(value); break;
        case DiagTiming::PollMs: diag::setPollMs(value); break;
    }
}
bool diagBlocksArm() { return diag::blocksArm(); }
bool diagDisarmsActive() { return diag::disarmsActive(); }
void setDiagDisarmHandler(void *ctx, DiagDisarmFn fn) { diag::setDisarmHandler(ctx, fn); }

} // namespace core_os
