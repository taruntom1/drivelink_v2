#pragma once

#include "drivelink/model.hpp"
#include <expected>

namespace drivelink
{
// Descriptor interpretation happens after parsing. Enum names, ref labels and
// source names share the string alternative; monostate represents an explicit null.
using ConfigScalar = std::variant<std::monostate, bool, int64_t, uint64_t, double, std::string>;

struct ConfigValue
{
    ConfigScalar value;
    std::string path;
};
using ConfigParams = std::map<std::string, ConfigValue>;

struct LoopConfig
{
    ConfigParams params;
};

struct InstanceConfig
{
    std::string type;
    std::string loop;
    ConfigParams params;
};

struct DeviceConfig
{
    std::optional<int64_t> version;
    std::optional<std::string> name;
    std::optional<std::string> id;
    std::optional<ConfigParams> system;
    std::optional<std::map<std::string, LoopConfig>> loops;
    std::optional<std::map<std::string, InstanceConfig>> instances;
};

struct ConfigValidationIssue
{
    std::string path;
    std::string message;
};
using ConfigIssues = std::vector<ConfigValidationIssue>;

struct ConfigOptions
{
    bool patch = false;
    bool reset_defaults = false;
    bool force_device = false;
};

struct ConfigExportOptions
{
    bool pending = false;
    bool all_params = false;
    bool include_device_id = false;
};

struct ConfigAddress
{
    uint8_t type;
    // For a planned add, resolve the actual instance ID by label after ADD_INSTANCE.
    std::optional<uint8_t> instance;
    std::string label;
};

struct ConfigBinding
{
    ConfigAddress target;
    std::optional<uint16_t> item; // Present for a source, absent for a wiring ref.
};

enum class ConfigWriteDomain { Pending, System, Loop, Offline };
enum class ConfigWritePhase { RaiseLimits, Clear, ConfigureLoops, StageModules, StageSystem, ApplyLive };

struct ConfigWrite
{
    ConfigAddress target;
    uint16_t item;
    std::variant<uint32_t, ConfigBinding> value;
    ConfigWriteDomain domain;
    ConfigWritePhase phase;
    std::optional<uint8_t> running_loop;
};

struct ConfigAdd
{
    ConfigAddress target;
    std::optional<ConfigAddress> loop; // Absent when adding a loop.
};

struct ConfigRemove { ConfigAddress target; };
struct ConfigSetName { std::string value; };
using ConfigOperation = std::variant<ConfigWrite, ConfigAdd, ConfigRemove, ConfigSetName>;

struct ConfigParamChange
{
    std::string name;
    std::optional<ConfigScalar> before;
    std::optional<ConfigScalar> after;
};

enum class ConfigLayoutAction { Add, Remove, Replace, Update };

struct ConfigLayoutChange
{
    ConfigLayoutAction action;
    std::string label;
    std::optional<std::string> before_type, after_type;
    std::optional<std::string> before_loop, after_loop;
    std::vector<ConfigParamChange> params;
};

struct ConfigDiff
{
    std::optional<std::pair<std::string, std::string>> name;
    std::vector<ConfigParamChange> system;
    std::vector<ConfigLayoutChange> loops, instances;
};

struct ConfigPlan
{
    // In execution order. Batch only adjacent writes of the same phase and
    // domain (and actual loop for Loop). Split before repeating an address
    // and item. Layout ops and device-name changes are individual calls.
    std::vector<ConfigOperation> operations;
    ConfigDiff diff;
    bool reboot_required = false;
    bool hasChanges() const { return !operations.empty(); }
};

// The snapshot must be a complete DeviceModel snapshot. The pending view is
// authoritative even when empty. These functions perform no device I/O.
std::expected<DeviceConfig, ConfigIssues> exportConfig(const DeviceSnapshot &snapshot,
                                                       const ConfigExportOptions &options = {});
// Validate the device ID's format. Only reconciliation checks that it matches.
ConfigIssues validateConfig(const DeviceSnapshot &snapshot, const DeviceConfig &config,
                            const ConfigOptions &options = {});
std::expected<ConfigPlan, ConfigIssues> planConfig(const DeviceSnapshot &snapshot, const DeviceConfig &config,
                                                  const ConfigOptions &options = {});
} // namespace drivelink
