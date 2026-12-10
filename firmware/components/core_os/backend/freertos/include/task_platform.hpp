#pragma once

#include <cstdint>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

namespace rtos_util::task_platform {

int32_t alreadyRunning();
int32_t invalidArgument();
int32_t create(TaskFunction_t entry, const char* name, uint32_t stack_bytes, void* arg,
               UBaseType_t priority, TaskHandle_t* handle, BaseType_t core_id);
uint32_t stackFreeBytes(TaskHandle_t handle);
void logSelfStop(const char* name);
void logJoinWait(const char* name);

} // namespace rtos_util::task_platform
