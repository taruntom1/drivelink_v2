#pragma once

#include "drivelink/config.hpp"
#include <string_view>

namespace drivelink
{
// Read one YAML 1.2 configuration mapping or its JSON equivalent. Descriptor
// validation and the full/patch distinction belong to validateConfig/planConfig.
std::expected<DeviceConfig, ConfigIssues> parseConfigYaml(std::string_view text);

// Emit the canonical flat form. The optional schema URI must be one line.
std::expected<std::string, ConfigIssues> emitConfigYaml(const DeviceConfig &config,
                                                       std::string_view schema_uri = {});
std::expected<std::string, ConfigIssues> emitConfigJson(const DeviceConfig &config);

// The editor schema covers the flat form. validateConfig still checks rules
// that JSON Schema cannot express, including wiring and byte-length limits.
std::string emitConfigSchema(const DeviceSnapshot &snapshot, bool patch = false);
} // namespace drivelink
