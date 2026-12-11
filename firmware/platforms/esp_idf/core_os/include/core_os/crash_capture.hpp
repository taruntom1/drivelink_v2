#pragma once

namespace core_os {

// Consume the retained panic record and cache the current build ID before tasks start.
void initializeCrashCapture();

} // namespace core_os
