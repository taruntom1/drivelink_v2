#include "rtos_sync.hpp"

#include <cassert>

namespace rtos_util {

static_assert(sizeof(Tick) == sizeof(TickType_t));
static_assert(kWaitForever == portMAX_DELAY);

Tick ticksNow() { return xTaskGetTickCount(); }
Tick ticksForMs(uint32_t ms)
{
    return static_cast<Tick>(static_cast<uint64_t>(ms) * configTICK_RATE_HZ / 1000U);
}
uint32_t msForTicks(Tick ticks)
{
    return static_cast<uint32_t>(static_cast<uint64_t>(ticks) * 1000U / configTICK_RATE_HZ);
}
void delayTicks(Tick ticks) { vTaskDelay(ticks); }

Queue::Queue(std::span<uint8_t> storage, size_t item_size)
{
    assert(item_size > 0 && storage.size() >= item_size && storage.size() % item_size == 0);
    m_state.handle = xQueueCreateStatic(storage.size() / item_size, item_size,
                                        storage.data(), &m_state.storage);
}

Queue::~Queue() { vQueueDelete(m_state.handle); }
bool Queue::send(const void* item) { return xQueueSend(m_state.handle, item, 0) == pdTRUE; }
bool Queue::receive(void* item, Tick timeout) { return xQueueReceive(m_state.handle, item, timeout) == pdTRUE; }
size_t Queue::size() const { return uxQueueMessagesWaiting(m_state.handle); }

TimedMutex::TimedMutex() { m_state.handle = xSemaphoreCreateMutexStatic(&m_state.storage); }
TimedMutex::~TimedMutex() { vSemaphoreDelete(m_state.handle); }
bool TimedMutex::tryLock(Tick timeout) { return xSemaphoreTake(m_state.handle, timeout) == pdTRUE; }
void TimedMutex::unlock() { (void)xSemaphoreGive(m_state.handle); }

RecursiveMutex::RecursiveMutex() { m_state.handle = xSemaphoreCreateRecursiveMutexStatic(&m_state.storage); }
RecursiveMutex::~RecursiveMutex() { vSemaphoreDelete(m_state.handle); }
void RecursiveMutex::lock() { (void)xSemaphoreTakeRecursive(m_state.handle, portMAX_DELAY); }
void RecursiveMutex::unlock() { (void)xSemaphoreGiveRecursive(m_state.handle); }

} // namespace rtos_util
