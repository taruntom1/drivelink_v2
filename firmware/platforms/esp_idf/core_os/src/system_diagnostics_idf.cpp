#include "core_os/crash_capture.hpp"
#include "core_os/system_diagnostics.hpp"

#include "esp_app_desc.h"
#include "esp_attr.h"
#include "esp_cpu.h"
#include "esp_memory_utils.h"
#include "esp_private/panic_internal.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "xtensa_context.h"
#include <algorithm>
#include <atomic>

namespace {
namespace p = drivelink::protocol;

struct RetainedFault {
    uint32_t pc, cause, address;
    uint32_t cpu;
    uint8_t elf[32];
    char task[16];
};

RTC_NOINIT_ATTR RetainedFault retained;
RTC_NOINIT_ATTR volatile uint32_t retained_checksum;
DRAM_ATTR uint8_t running_elf[32];
p::CrashRecord last;
std::array<std::atomic<TaskHandle_t>, p::kFixedTaskCount> cached_handles{};
std::atomic<bool> handles_cached{false};

uint32_t IRAM_ATTR faultChecksum(const RetainedFault &fault)
{
    uint32_t value = 2166136261U;
    const auto *bytes = reinterpret_cast<const uint8_t *>(&fault);
    for (size_t i=0;i<sizeof(fault);++i) { value = (value ^ bytes[i]) * 16777619U; }
    return value | 1U;
}
}

extern "C" void __real_esp_panic_handler(panic_info_t *info);

extern "C" void IRAM_ATTR __wrap_esp_panic_handler(panic_info_t *info)
{
    retained_checksum = 0;
    const auto *frame = static_cast<const XtExcFrame *>(info->frame);
    retained.pc = frame ? reinterpret_cast<uintptr_t>(esp_cpu_pc_to_addr(frame->pc)) : 0;
    // The watchdog and explicit abort paths need not supply exception registers.
    const bool exception = frame && info->exception == PANIC_EXCEPTION_FAULT && !info->pseudo_excause && !g_panic_abort;
    retained.cause = exception ? frame->exccause : 0;
    retained.address = exception ? frame->excvaddr : 0;
    retained.cpu = static_cast<uint32_t>(info->core);
    for (size_t i=0;i<sizeof(running_elf);++i) { retained.elf[i] = running_elf[i]; }
    const auto task = xTaskGetCurrentTaskHandle();
    const char *name = task && esp_ptr_in_dram(task) ? pcTaskGetName(task) : nullptr;
    for (auto &c : retained.task) {
        c = name && esp_ptr_in_dram(name) ? *name++ : '\0';
        if (!c) { name = nullptr; }
    }
    asm volatile ("memw" ::: "memory");
    retained_checksum = faultChecksum(retained);
    __real_esp_panic_handler(info);
}

namespace core_os {

void initializeCrashCapture()
{
    const auto reason = esp_reset_reason();
    last.reset_reason = static_cast<uint8_t>(reason);
    const bool watchdog = reason == ESP_RST_INT_WDT || reason == ESP_RST_TASK_WDT || reason == ESP_RST_WDT;
    if ((reason == ESP_RST_PANIC || watchdog) && retained_checksum == faultChecksum(retained)) {
        last.kind = watchdog ? p::CrashKind::Watchdog : p::CrashKind::Panic;
        last.pc = retained.pc;
        last.cause = retained.cause;
        last.address = retained.address;
        last.cpu = static_cast<uint8_t>(retained.cpu);
        std::ranges::copy(retained.elf, last.elf_sha256.begin());
        std::ranges::copy(retained.task, last.task.begin());
    }
    retained_checksum = 0;
    std::ranges::copy(esp_app_get_description()->app_elf_sha256, running_elf);
}

p::CrashRecord lastCrashRecord() { return last; }

void cacheFixedTaskHandles()
{
    for (size_t i=0;i<p::kFixedTaskNames.size();++i) {
        cached_handles[i].store(xTaskGetHandle(p::kFixedTaskNames[i]), std::memory_order_relaxed);
    }
    handles_cached.store(true, std::memory_order_release);
}

size_t fixedTaskStats(std::span<p::TaskStats> rows)
{
    const bool cached = handles_cached.load(std::memory_order_acquire);
    size_t count = 0;
    for (size_t i=0;i<p::kFixedTaskNames.size() && count<rows.size();++i) {
        const auto task = cached ? cached_handles[i].load(std::memory_order_relaxed)
                                 : xTaskGetHandle(p::kFixedTaskNames[i]);
        if (task) {
            auto &row = rows[count++];
            row = {};
            row.kind = static_cast<p::TaskKind>(i);
            row.free_stack = static_cast<uint32_t>(uxTaskGetStackHighWaterMark(task));
        }
    }
    return count;
}

} // namespace core_os
