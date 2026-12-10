#pragma once

#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <span>
#include <thread>

namespace rtos_util::detail {

struct QueueState {
    std::mutex mutex;
    std::condition_variable available;
    std::span<uint8_t> storage;
    size_t item_size = 0;
    size_t read = 0;
    size_t count = 0;
};

struct MutexState {
    std::timed_mutex mutex;
};

struct RecursiveMutexState {
    std::recursive_mutex mutex;
};

struct TaskState {
    std::thread worker;
    std::mutex mutex;
    std::condition_variable wake;
    bool notified = false;
};

} // namespace rtos_util::detail
