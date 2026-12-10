#include "stoppable_task.hpp"

#include <utility>

#include "task_platform.hpp"

namespace rtos_util {

namespace {
constexpr TickType_t kJoinWarnInterval = pdMS_TO_TICKS(1000);
} // namespace

StoppableTask::StoppableTask()
{
    m_state.done = xSemaphoreCreateBinaryStatic(&m_state.done_storage);
}

StoppableTask::~StoppableTask()
{
    stop();
    vSemaphoreDelete(m_state.done);
}

int32_t StoppableTask::start(const char* name, uint32_t stack_bytes, uint32_t priority, Body body,
                             int32_t core_id)
{
    if (isRunning()) {
        return task_platform::alreadyRunning();
    }
    if (!body) {
        return task_platform::invalidArgument();
    }

    m_body = std::move(body);
    m_name = (name != nullptr) ? name : "";
    m_stop_requested.store(false, std::memory_order_release);

    TaskHandle_t handle = nullptr;
    const auto err = task_platform::create(&StoppableTask::entry, m_name, stack_bytes, this,
                                           priority, &handle, core_id);
    if (err != 0) {
        m_body = nullptr;
        return err;
    }
    m_state.handle.store(handle, std::memory_order_release);
    return 0;
}

void StoppableTask::requestStop()
{
    m_stop_requested.store(true, std::memory_order_release);
    // The handle stays valid until stop() deletes the task: after the body
    // returns, entry() parks the task instead of deleting itself.
    notify();
}

void StoppableTask::stop()
{
    TaskHandle_t handle = m_state.handle.load(std::memory_order_acquire);
    if (handle == nullptr) {
        return;
    }
    if (handle == xTaskGetCurrentTaskHandle()) {
        task_platform::logSelfStop(m_name);
        return;
    }

    requestStop();

    while (xSemaphoreTake(m_state.done, kJoinWarnInterval) != pdTRUE) {
        task_platform::logJoinWait(m_name);
        notify();
    }

    // The body has returned and holds nothing; the task is parked in entry().
    vTaskDelete(handle);
    m_state.handle.store(nullptr, std::memory_order_release);
    m_body = nullptr;
}

bool StoppableTask::isRunning() const
{
    return m_state.handle.load(std::memory_order_acquire) != nullptr;
}

bool StoppableTask::stopRequested() const
{
    return m_stop_requested.load(std::memory_order_acquire);
}

void StoppableTask::notify()
{
    TaskHandle_t handle = m_state.handle.load(std::memory_order_acquire);
    if (handle != nullptr) {
        xTaskNotifyGive(handle);
    }
}

uint32_t StoppableTask::stackHighWaterMark() const
{
    TaskHandle_t handle = m_state.handle.load(std::memory_order_acquire);
    return handle != nullptr ? task_platform::stackFreeBytes(handle) : 0U;
}

void StoppableTask::waitForNotification(Tick timeout)
{
    (void)ulTaskNotifyTake(pdTRUE, timeout);
}

bool StoppableTask::sleepFor(Tick ticks)
{
    Tick last_wake = xTaskGetTickCount();
    return sleepUntil(last_wake, ticks);
}

bool StoppableTask::sleepUntil(Tick& last_wake, Tick period)
{
    // A period that rounded down to 0 ticks (pdMS_TO_TICKS of a value below
    // one tick) would return immediately every time and spin the caller.
    if (period == 0) {
        period = 1;
    }
    while (!stopRequested()) {
        // Unsigned arithmetic handles tick-count wrap-around.
        const Tick elapsed = xTaskGetTickCount() - last_wake;
        if (elapsed >= period) {
            last_wake += period;
            return true;
        }
        waitForNotification(period - elapsed);
    }
    return false;
}

void StoppableTask::entry(void* arg)
{
    auto* self = static_cast<StoppableTask*>(arg);
    self->m_body();
    xSemaphoreGive(self->m_state.done);
    // Do not touch `self` past this point: the owner may destroy it as soon
    // as it sees the semaphore. Park until the owner deletes this task.
    for (;;) {
        vTaskSuspend(nullptr);
    }
}

} // namespace rtos_util
