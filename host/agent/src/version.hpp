#pragma once
// Build version generated at configure time into agent_version.cpp so a
// commit-only change recompiles one TU instead of drivelink_agent_core
// and agent_tests.
namespace drivelink::agent
{
const char *buildVersion() noexcept;
} // namespace drivelink::agent
