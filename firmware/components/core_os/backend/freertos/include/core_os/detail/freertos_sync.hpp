#pragma once

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

namespace core_os::detail {

struct MutexState {
    StaticSemaphore_t storage;
    SemaphoreHandle_t handle;
};

struct EventState {
    StaticSemaphore_t storage;
    SemaphoreHandle_t handle;
};

} // namespace core_os::detail
