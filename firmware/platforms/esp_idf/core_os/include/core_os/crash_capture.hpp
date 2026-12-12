#pragma once

namespace core_os {

// Consume the retained panic record and cache the current build ID before tasks start.
void initializeCrashCapture();
// Cache fixed firmware task handles once all fixed tasks have started so GetTaskStats
// never calls xTaskGetHandle() (which walks all task lists under the kernel lock).
void cacheFixedTaskHandles();

} // namespace core_os
