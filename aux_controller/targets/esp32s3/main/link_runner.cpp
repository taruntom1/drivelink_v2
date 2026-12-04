#include "link_runner.hpp"

#include "esp_log.h"
#include "esp_task_wdt.h"
#include "sdkconfig.h"
#include "tick_util.hpp"

namespace aux_s3 {
namespace {

const char *const TAG = "aux_link";
constexpr int64_t kSnapshotUs = 1000000;
/// The longest sleep: the poll timer normally wakes the task far sooner.
constexpr uint32_t kMaxSleepMs = 10;

} // namespace

LinkRunner::~LinkRunner()
{
    if (m_timer != nullptr) {
        (void)esp_timer_stop(m_timer);
        (void)esp_timer_delete(m_timer);
    }
    m_task.stop();
}

void LinkRunner::onTimer(void *arg) { static_cast<LinkRunner *>(arg)->m_wake.fromTask(); }

esp_err_t LinkRunner::start()
{
    esp_err_t err = m_task.start("aux_link", CONFIG_AUX_S3_LINK_TASK_STACK, CONFIG_AUX_S3_LINK_TASK_PRIORITY,
                                 [this] { body(); }, CONFIG_AUX_S3_LINK_TASK_CORE);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "link task: %s", esp_err_to_name(err));
        return err;
    }
    esp_timer_create_args_t args = {};
    args.callback = onTimer;
    args.arg = this;
    args.dispatch_method = ESP_TIMER_TASK;
    args.name = "aux_poll";
    err = esp_timer_create(&args, &m_timer);
    if (err == ESP_OK) {
        err = esp_timer_start_periodic(m_timer, 1000000U / CONFIG_AUX_S3_POLL_HZ);
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "poll timer: %s", esp_err_to_name(err));
    }
    return err;
}

void LinkRunner::body()
{
    m_wake.bind(xTaskGetCurrentTaskHandle());
    const esp_err_t err = m_transport.start(m_slave, m_wake);
    if (err != ESP_OK) {
        // No transport: the slave never runs, so every output stays off.
        ESP_LOGE(TAG, "transport start: %s", esp_err_to_name(err));
        return;
    }
    {
        portENTER_CRITICAL(&m_snapshot_lock);
        m_snapshot.transport_started = true;
        portEXIT_CRITICAL(&m_snapshot_lock);
    }
    const bool on_wdt = esp_task_wdt_add(nullptr) == ESP_OK;
    if (!on_wdt) {
        ESP_LOGW(TAG, "link task is not on the task watchdog");
    }

    int64_t next_snapshot = esp_timer_get_time() + kSnapshotUs;
    uint32_t max_service_us = 0;
    while (!m_task.stopRequested()) {
        (void)ulTaskNotifyTake(pdTRUE, rtos_util::msToTicksCeil(kMaxSleepMs));
        ++m_wakes;
        const int64_t now = esp_timer_get_time();
        m_transport.service(now);
        if (m_slave.poll(linkTime(esp_timer_get_time()))) {
            m_transport.replyChanged(esp_timer_get_time());
        }
        const int64_t end = esp_timer_get_time();
        const auto took = static_cast<uint32_t>(end - now);
        if (took > max_service_us) {
            max_service_us = took;
        }
        if (on_wdt) {
            (void)esp_task_wdt_reset();
        }
        if (end >= next_snapshot) {
            next_snapshot = end + kSnapshotUs;
            takeSnapshot(max_service_us);
            max_service_us = 0;
        }
    }
    if (on_wdt) {
        (void)esp_task_wdt_delete(nullptr);
    }
}

void LinkRunner::takeSnapshot(uint32_t max_service_us)
{
    Snapshot s;
    s.counters = m_slave.counters();
    s.stats = m_slave.stats();
    s.active_epoch = m_slave.activeEpoch();
    s.wire_epoch = m_slave.wireEpoch();
    s.pending_switch = m_slave.pendingLayoutSwitch();
    s.watchdog_tripped = m_slave.channels().watchdogTripped();
    s.wakes = m_wakes;
    s.max_service_us = max_service_us;
    s.transport_started = true;
    portENTER_CRITICAL(&m_snapshot_lock);
    m_snapshot = s;
    portEXIT_CRITICAL(&m_snapshot_lock);
}

LinkRunner::Snapshot LinkRunner::snapshot() const
{
    portENTER_CRITICAL(&m_snapshot_lock);
    const Snapshot s = m_snapshot;
    portEXIT_CRITICAL(&m_snapshot_lock);
    return s;
}

} // namespace aux_s3
