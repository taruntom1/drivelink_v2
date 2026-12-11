#pragma once

#include "drivelink/protocol/system_diagnostics.hpp"

namespace core_os {

// Config owner only. These reads never suspend the scheduler to scan stacks.
size_t fixedTaskStats(std::span<drivelink::protocol::TaskStats> rows);
drivelink::protocol::CrashRecord lastCrashRecord();

} // namespace core_os
