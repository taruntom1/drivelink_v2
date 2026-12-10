#include "core_os/event.hpp"
#include "core_os/mutex.hpp"
#include "tick_util.hpp"

namespace core_os {

// -- Mutex ---------------------------------------------------------------------

Mutex::Mutex() : m_state{}
{
    // Static storage: cannot fail.
    m_state.handle = xSemaphoreCreateMutexStatic(&m_state.storage);
}

Mutex::~Mutex()
{
    vSemaphoreDelete(m_state.handle);
}

void Mutex::lock()
{
    (void)xSemaphoreTake(m_state.handle, portMAX_DELAY);
}

bool Mutex::tryLock()
{
    return xSemaphoreTake(m_state.handle, 0) == pdTRUE;
}

void Mutex::unlock()
{
    (void)xSemaphoreGive(m_state.handle);
}

// -- Event ---------------------------------------------------------------------

Event::Event() : m_state{}
{
    m_state.handle = xSemaphoreCreateBinaryStatic(&m_state.storage);
}

Event::~Event()
{
    vSemaphoreDelete(m_state.handle);
}

void Event::signal()
{
    // Giving a binary semaphore that is already given fails harmlessly.
    (void)xSemaphoreGive(m_state.handle);
}

bool Event::wait(uint32_t timeout_us)
{
    TickType_t ticks = 0;
    if (timeout_us > 0U) {
        // Round up to ticks, plus one: a wait of n ticks can end up to one
        // tick early, and the timeout is a minimum.
        const auto ms = static_cast<uint32_t>((static_cast<uint64_t>(timeout_us) + 999U) / 1000U);
        ticks = rtos_util::msToTicksCeil(ms) + 1U;
    }
    return xSemaphoreTake(m_state.handle, ticks) == pdTRUE;
}

void Event::clear()
{
    (void)xSemaphoreTake(m_state.handle, 0);
}

} // namespace core_os
