#include "stats.hpp"

#include <cinttypes>
#include <cstdio>

#include "esp_log.h"
#include "sdkconfig.h"
#include "tick_util.hpp"

namespace aux_s3 {
namespace {

const char *const TAG = "aux_stats";
// printf with many arguments: 3 KiB left 940 bytes free on the bench.
constexpr uint32_t kStackBytes = 4096;
constexpr UBaseType_t kPriority = 2;

} // namespace

esp_err_t StatsPrinter::start()
{
#if CONFIG_AUX_S3_STATS_LOG
    const esp_err_t err = m_task.start("aux_stats", kStackBytes, kPriority, [this] { body(); }, 0);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "stats task: %s", esp_err_to_name(err));
    }
    return err;
#else
    return ESP_OK;
#endif
}

void StatsPrinter::body()
{
#if CONFIG_AUX_S3_STATS_LOG
    const TickType_t period = rtos_util::msToTicksCeil(CONFIG_AUX_S3_STATS_PERIOD_MS);
    TickType_t last = xTaskGetTickCount();
    while (m_task.sleepUntil(last, period)) {
        print();
    }
#endif
}

void StatsPrinter::print()
{
    const LinkRunner::Snapshot s = m_runner.snapshot();
    const auto &c = s.counters;
    printf("aux link: cyc_good=%" PRIu32 " crc=%" PRIu32 " header=%" PRIu32 " epoch_mismatch=%" PRIu32
           " mbx_good=%" PRIu32 " mbx_err=%" PRIu32 " mbx_dup=%" PRIu32 " trips=%" PRIu32
           " unexpected_packed=%" PRIu32 " mbx_out_of_order=%" PRIu32 " mbx_dropped=%" PRIu32
           " epoch=%u wire_epoch=%u switch=%d latched=%d wakes=%" PRIu32 " max_service_us=%" PRIu32 "\n",
           c.cyclic_good, c.cyclic_crc_errors, c.cyclic_header_errors, c.cyclic_epoch_mismatches, c.mailbox_good,
           c.mailbox_errors, c.mailbox_duplicates, c.watchdog_trips, s.stats.unexpected_packed,
           s.stats.mailbox_out_of_order, s.stats.mailbox_dropped, s.active_epoch, s.wire_epoch,
           s.pending_switch ? 1 : 0, s.watchdog_tripped ? 1 : 0, s.wakes, s.max_service_us);
    printf("aux control: ticks=%" PRIu32 " missed=%" PRIu32 " max_lateness_us=%" PRIu32
           " timer_errors=%" PRIu32 "\n",
           s.control.ticks, s.control.missed, s.control.max_lateness_us, s.timer_errors);
    printf("aux driver:");
    for (const NamedCounter &n : m_transport.counters()) {
        printf(" %s=%" PRIu32, n.name, n.value->load(std::memory_order_relaxed));
    }
    printf(" hal_write_err=%" PRIu32 " hal_open_fail=%" PRIu32 " stack_free link=%" PRIu32 " stats=%" PRIu32 "\n",
           m_hal.writeErrors().load(std::memory_order_relaxed), m_hal.openFailures().load(std::memory_order_relaxed),
           m_runner.stackFree(), m_task.stackHighWaterMark());
}

} // namespace aux_s3
