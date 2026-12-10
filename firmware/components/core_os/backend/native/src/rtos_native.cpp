#include "rtos_sync.hpp"
#include "stoppable_task.hpp"

#include <algorithm>
#include <cassert>
#include <chrono>
#include <cstring>
#include <system_error>
#include <utility>

namespace rtos_util {
namespace {
using Milliseconds = std::chrono::milliseconds;
}

Tick ticksNow()
{
    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    return static_cast<Tick>(std::chrono::duration_cast<Milliseconds>(now).count());
}
Tick ticksForMs(uint32_t ms) { return ms; }
uint32_t msForTicks(Tick ticks) { return ticks; }
void delayTicks(Tick ticks) { std::this_thread::sleep_for(Milliseconds(ticks)); }

Queue::Queue(std::span<uint8_t> storage, size_t item_size)
{
    assert(item_size > 0 && storage.size() >= item_size && storage.size() % item_size == 0);
    m_state.storage = storage;
    m_state.item_size = item_size;
}

Queue::~Queue() = default;

bool Queue::send(const void* item)
{
    {
        std::lock_guard lock(m_state.mutex);
        const size_t capacity = m_state.storage.size() / m_state.item_size;
        if (m_state.count == capacity) {
            return false;
        }
        const size_t index = (m_state.read + m_state.count) % capacity;
        std::memcpy(m_state.storage.data() + index * m_state.item_size, item, m_state.item_size);
        ++m_state.count;
    }
    m_state.available.notify_one();
    return true;
}

bool Queue::receive(void* item, Tick timeout)
{
    std::unique_lock lock(m_state.mutex);
    const auto has_item = [this] { return m_state.count != 0; };
    if (timeout == kWaitForever) {
        m_state.available.wait(lock, has_item);
    } else if (!m_state.available.wait_for(lock, Milliseconds(timeout), has_item)) {
        return false;
    }
    std::memcpy(item, m_state.storage.data() + m_state.read * m_state.item_size, m_state.item_size);
    m_state.read = (m_state.read + 1) % (m_state.storage.size() / m_state.item_size);
    --m_state.count;
    return true;
}

size_t Queue::size() const
{
    std::lock_guard lock(m_state.mutex);
    return m_state.count;
}

TimedMutex::TimedMutex() = default;
TimedMutex::~TimedMutex() = default;
bool TimedMutex::tryLock(Tick timeout)
{
    return timeout == 0 ? m_state.mutex.try_lock() : m_state.mutex.try_lock_for(Milliseconds(timeout));
}
void TimedMutex::unlock() { m_state.mutex.unlock(); }

RecursiveMutex::RecursiveMutex() = default;
RecursiveMutex::~RecursiveMutex() = default;
void RecursiveMutex::lock() { m_state.mutex.lock(); }
void RecursiveMutex::unlock() { m_state.mutex.unlock(); }

StoppableTask::StoppableTask() = default;
StoppableTask::~StoppableTask() { stop(); }

int32_t StoppableTask::start(const char*, uint32_t stack_bytes, uint32_t, Body body, int32_t)
{
    if (isRunning() || !body || stack_bytes == 0) {
        return -1;
    }
    m_state.notified = false;
    m_stop_requested.store(false, std::memory_order_release);
    try {
        m_state.worker = std::thread(std::move(body));
    } catch (const std::system_error&) {
        return -1;
    }
    return 0;
}

void StoppableTask::requestStop()
{
    m_stop_requested.store(true, std::memory_order_release);
    notify();
}

void StoppableTask::stop()
{
    if (m_state.worker.joinable() && m_state.worker.get_id() != std::this_thread::get_id()) {
        requestStop();
        m_state.worker.join();
    }
}

bool StoppableTask::isRunning() const { return m_state.worker.joinable(); }
bool StoppableTask::stopRequested() const { return m_stop_requested.load(std::memory_order_acquire); }
uint32_t StoppableTask::stackHighWaterMark() const { return 0; }

void StoppableTask::notify()
{
    {
        std::lock_guard lock(m_state.mutex);
        m_state.notified = true;
    }
    m_state.wake.notify_one();
}

void StoppableTask::waitForNotification(Tick timeout)
{
    std::unique_lock lock(m_state.mutex);
    m_state.wake.wait_for(lock, Milliseconds(timeout), [this] { return m_state.notified; });
    m_state.notified = false;
}

bool StoppableTask::sleepFor(Tick ticks)
{
    auto last_wake = ticksNow();
    return sleepUntil(last_wake, ticks);
}

bool StoppableTask::sleepUntil(Tick& last_wake, Tick period)
{
    period = std::max<Tick>(1, period);
    while (!stopRequested()) {
        const Tick elapsed = ticksNow() - last_wake;
        if (elapsed >= period) {
            last_wake += period;
            return true;
        }
        waitForNotification(period - elapsed);
    }
    return false;
}

} // namespace rtos_util
