#pragma once

#include <atomic>
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

namespace rtos_util::detail {

struct QueueState {
    StaticQueue_t storage{};
    QueueHandle_t handle = nullptr;
};

struct MutexState {
    StaticSemaphore_t storage{};
    SemaphoreHandle_t handle = nullptr;
};

using RecursiveMutexState = MutexState;

struct TaskState {
    std::atomic<TaskHandle_t> handle{nullptr};
    StaticSemaphore_t done_storage{};
    SemaphoreHandle_t done = nullptr;
};

} // namespace rtos_util::detail
