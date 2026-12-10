#pragma once

// A low-priority task that prints the link's counters, the slave driver's
// counters, the HAL's error counts and the tasks' free stack on the console
// every CONFIG_AUX_S3_STATS_PERIOD_MS. It reads the link task's snapshot and
// the drivers' atomic counters only: nothing on the link path logs.

#include "esp_err.h"
#include "link_runner.hpp"
#include "s3_hal.hpp"
#include "stoppable_task.hpp"
#include "transport.hpp"

namespace aux_s3 {

class StatsPrinter {
public:
    StatsPrinter(const LinkRunner &runner, const Transport &transport, const S3Hal &hal)
        : m_runner(runner), m_transport(transport), m_hal(hal)
    {
    }

    esp_err_t start();

private:
    void body();
    void print();

    const LinkRunner &m_runner;
    const Transport &m_transport;
    const S3Hal &m_hal;
    rtos_util::StoppableTask m_task;
};

} // namespace aux_s3
