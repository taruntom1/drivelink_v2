#pragma once

// The seam between the link task and a slave driver (SPI or I2C). The
// driver's interrupts only capture bytes and timestamps and wake the link
// task; the link task makes every LinkSlave call (design §7: "a request
// arrived, here is the prepared reply, an exchange started at t").

#include <atomic>
#include <cstdint>
#include <span>

#include "drivelink/aux_common/link_slave.hpp"
#include "esp_attr.h"
#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

namespace aux_s3 {

/// Wakes the link task (a task notification). Safe from an ISR and from any
/// task; a no-op until the link task binds it.
class Wake {
public:
    void bind(TaskHandle_t task) { m_task.store(task, std::memory_order_release); }

    void IRAM_ATTR fromIsr()
    {
        TaskHandle_t task = m_task.load(std::memory_order_acquire);
        if (task != nullptr) {
            BaseType_t woken = pdFALSE;
            vTaskNotifyGiveFromISR(task, &woken);
            if (woken == pdTRUE) {
                portYIELD_FROM_ISR();
            }
        }
    }

    void fromTask()
    {
        TaskHandle_t task = m_task.load(std::memory_order_acquire);
        if (task != nullptr) {
            xTaskNotifyGive(task);
        }
    }

private:
    std::atomic<TaskHandle_t> m_task{nullptr};
};

/// A driver counter the stats task prints.
struct NamedCounter {
    const char *name;
    const std::atomic<uint32_t> *value;
};

class Transport {
public:
    Transport() = default;
    Transport(const Transport &) = delete;
    Transport &operator=(const Transport &) = delete;
    virtual ~Transport() = default;

    /// Set the peripheral up with the slave's prepared reply loaded. Called
    /// once, from the link task, after LinkSlave::init(). An interrupt the
    /// driver allocates here runs on the link task's core; GPIO interrupts
    /// (SPI's NSS edges) run on the core that installed the GPIO interrupt
    /// service (app_main's, core 0). Either way the driver shares state with
    /// them under its spinlock.
    virtual esp_err_t start(drivelink::aux_common::LinkSlave &slave, Wake &wake) = 0;

    /// From the link task on every wake: hand finished transfers to the
    /// slave (LinkSlave::onTransfer) and load its next reply.
    virtual void service(int64_t now_us) = 0;

    /// LinkSlave::poll() rebuilt the prepared reply (the watchdog latch set):
    /// load it where the driver can do so without touching an exchange.
    virtual void replyChanged(int64_t now_us) = 0;

    virtual std::span<const NamedCounter> counters() const = 0;
};

/// LinkSlave's time: the low 32 bits of esp_timer's µs (it compares spans
/// across the wrap).
inline drivelink::aux_common::TimeUs linkTime(int64_t us)
{
    return static_cast<drivelink::aux_common::TimeUs>(static_cast<uint64_t>(us));
}

} // namespace aux_s3
