#include "task_platform.hpp"

#include "core_os/types.hpp"

namespace rtos_util::task_platform {

int32_t alreadyRunning() { return -1; }
int32_t invalidArgument() { return -1; }

int32_t create(TaskFunction_t entry, const char* name, uint32_t stack_bytes, void* arg,
               UBaseType_t priority, TaskHandle_t* handle, BaseType_t core_id)
{
    if (stack_bytes == 0 || priority >= configMAX_PRIORITIES ||
        (core_id != -1 && core_id != 0)) {
        return invalidArgument();
    }
    const auto words = (stack_bytes - 1) / sizeof(StackType_t) + 1;
    return xTaskCreate(entry, name, words, arg, priority, handle) == pdPASS
        ? core_os::kOk : -1;
}

uint32_t stackFreeBytes(TaskHandle_t handle)
{
    return uxTaskGetStackHighWaterMark(handle) * sizeof(StackType_t);
}

} // namespace rtos_util::task_platform
