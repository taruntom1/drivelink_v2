#pragma once
// Build identity generated at configure time into vdev_build_info.cpp so a
// commit-only change recompiles one TU instead of all of drivelink-vdev.
namespace drivelink::vdev
{
const char *buildId() noexcept;
const char *version() noexcept;
} // namespace drivelink::vdev
