#pragma once

// The link task: the one context that calls LinkSlave, its Hal and the slave
// driver (aux_common's "one context at a time"). It sleeps on a task
// notification; the driver interrupts, periodic poll timer and next
// closed-loop deadline wake it. On every wake it services the driver
// (finished transfers to LinkSlave, the next reply loaded) and runs
// LinkSlave::poll() (the watchdog, reversals and due control ticks). It is on the
// task watchdog: a hung link task resets the aux, and every output goes back
// to its reset state.
//
// Once a second it copies LinkSlave's counters into a snapshot the stats
// task reads under a spinlock.

#include <cstdint>
#include <optional>

#include "drivelink/aux_common/link_slave.hpp"
#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "stoppable_task.hpp"
#include "task_timer.hpp"
#include "transport.hpp"

namespace aux_s3 {

class LinkRunner {
public:
    struct Snapshot {
        drivelink::protocol::aux_link::Counters counters;
        drivelink::aux_common::SlaveStats stats;
        drivelink::aux_common::ChannelBank::ControlTiming control;
        uint16_t active_epoch = 0;
        uint16_t wire_epoch = 0;
        bool pending_switch = false;
        bool watchdog_tripped = false;
        uint32_t wakes = 0;
        uint32_t max_service_us = 0; ///< longest service + poll since the last snapshot
        uint32_t timer_errors = 0;
        bool transport_started = false;
    };

    LinkRunner(drivelink::aux_common::LinkSlave &slave, Transport &transport)
        : m_slave(slave), m_transport(transport)
    {
    }
    ~LinkRunner();

    LinkRunner(const LinkRunner &) = delete;
    LinkRunner &operator=(const LinkRunner &) = delete;

    /// Start the link task and the poll timer. LinkSlave::init() must have
    /// succeeded.
    esp_err_t start();

    Snapshot snapshot() const;
    uint32_t stackFree() const { return m_task.stackHighWaterMark(); }

private:
    void body();
    void takeSnapshot(uint32_t max_service_us);
    void scheduleControl(drivelink::aux_common::TimeUs now);

    drivelink::aux_common::LinkSlave &m_slave;
    Transport &m_transport;
    Wake m_wake;
    rtos_util::StoppableTask m_task;
    rtos_util::TaskTimer m_poll_timer;
    rtos_util::TaskTimer m_control_timer;
    std::optional<drivelink::aux_common::TimeUs> m_control_deadline;
    uint32_t m_timer_errors = 0;

    mutable portMUX_TYPE m_snapshot_lock = portMUX_INITIALIZER_UNLOCKED;
    Snapshot m_snapshot;
    uint32_t m_wakes = 0;
};

} // namespace aux_s3
