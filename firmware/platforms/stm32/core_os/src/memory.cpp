#include "core_os/memory.hpp"

#include "FreeRTOS.h"

// Use the same internal heap for C++ allocations and FreeRTOS tasks. The
// application linker wraps malloc/free; setup may allocate, hot paths may not.
extern "C" void* __wrap_malloc(size_t size)
{
    return pvPortMalloc(size == 0 ? 1 : size);
}

extern "C" void __wrap_free(void* pointer)
{
    vPortFree(pointer);
}

size_t core_os::freeInternalBytes()
{
    return xPortGetFreeHeapSize();
}
