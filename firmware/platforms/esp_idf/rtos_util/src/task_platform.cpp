#include "task_platform.hpp"

#include "esp_err.h"
#include "esp_log.h"

namespace rtos_util::task_platform {
namespace {
const char* const TAG = "stoppable_task";
}

int32_t alreadyRunning() { return ESP_ERR_INVALID_STATE; }
int32_t invalidArgument() { return ESP_ERR_INVALID_ARG; }

int32_t create(TaskFunction_t entry, const char* name, uint32_t stack_bytes, void* arg,
               UBaseType_t priority, TaskHandle_t* handle, BaseType_t core_id)
{
    if (core_id == -1) {
        core_id = tskNO_AFFINITY;
    }
    if (core_id != tskNO_AFFINITY && (core_id < 0 || core_id >= portNUM_PROCESSORS)) {
        ESP_LOGE(TAG, "%s: invalid core_id %d", name, static_cast<int>(core_id));
        return ESP_ERR_INVALID_ARG;
    }
    return xTaskCreatePinnedToCore(entry, name, stack_bytes, arg, priority, handle, core_id) == pdPASS
        ? ESP_OK : ESP_ERR_NO_MEM;
}

uint32_t stackFreeBytes(TaskHandle_t handle)
{
    return static_cast<uint32_t>(uxTaskGetStackHighWaterMark(handle));
}

void logSelfStop(const char* name)
{
    ESP_LOGE(TAG, "%s: stop() called from the task itself; ignoring", name);
}

void logJoinWait(const char* name)
{
    ESP_LOGW(TAG, "%s: still waiting for task to stop", name);
}

} // namespace rtos_util::task_platform
