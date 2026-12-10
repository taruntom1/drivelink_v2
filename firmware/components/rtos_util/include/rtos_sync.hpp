#pragma once

#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>

#include "rtos_backend.hpp"

namespace rtos_util {

using Tick = uint32_t;
inline constexpr Tick kWaitForever = std::numeric_limits<Tick>::max();

Tick ticksNow();
Tick ticksForMs(uint32_t ms);
uint32_t msForTicks(Tick ticks);
void delayTicks(Tick ticks);

/// A fixed-capacity FIFO that copies trivially copyable items to caller-owned
/// storage. Supply a positive item size and a whole number of items. Destroy
/// the queue after its producers and consumers have stopped.
class Queue {
public:
    Queue(std::span<uint8_t> storage, size_t item_size);
    ~Queue();
    Queue(const Queue&) = delete;
    Queue& operator=(const Queue&) = delete;

    /// One attempt. Returns false if the queue is full.
    bool send(const void* item);
    bool receive(void* item, Tick timeout = 0);
    size_t size() const;

private:
    mutable detail::QueueState m_state;
};

class TimedMutex {
public:
    TimedMutex();
    ~TimedMutex();
    TimedMutex(const TimedMutex&) = delete;
    TimedMutex& operator=(const TimedMutex&) = delete;

    bool tryLock(Tick timeout = 0);
    void unlock();

private:
    detail::MutexState m_state;
};

class RecursiveMutex {
public:
    RecursiveMutex();
    ~RecursiveMutex();
    RecursiveMutex(const RecursiveMutex&) = delete;
    RecursiveMutex& operator=(const RecursiveMutex&) = delete;

    void lock();
    void unlock();

private:
    detail::RecursiveMutexState m_state;
};

} // namespace rtos_util
