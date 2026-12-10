#include "drivelink/config_yaml.hpp"
#include "emit_tree.hpp"

namespace drivelink
{
namespace
{
using config_yaml::EmitTree;

void writeParams(const EmitTree &out, ryml::NodeRef map, const ConfigParams &params)
{
    out.map(map);
    for (const auto &[name, param] : params)
    {
        const auto node = out.member(map, name);
        std::visit([&](const auto &value) {
            using Value = std::decay_t<decltype(value)>;
            if constexpr (std::is_same_v<Value, std::monostate>) { out.literal(node, "null"); }
            else if constexpr (std::is_same_v<Value, bool>) { out.literal(node, value ? "true" : "false"); }
            else if constexpr (std::is_same_v<Value, std::string>) { out.string(node, value); }
            else
            {
                if constexpr (std::is_same_v<Value, double>)
                {
                    if (!std::isfinite(value))
                    {
                        throw ConfigValidationIssue{param.path.empty() ? name : param.path, "expected a finite number"};
                    }
                }
                out.number(node, value);
            }
        }, param.value);
    }
}

std::expected<std::string, ConfigIssues> emit(const DeviceConfig &config, bool json)
{
    try
    {
        EmitTree out(json);
        const auto root = out.root();
        out.map(root);
        if (config.version) { out.number(out.member(root, "version"), *config.version); }
        if (config.name || config.id)
        {
            const auto device = out.member(root, "device");
            out.map(device);
            if (config.name) { out.string(out.member(device, "name"), *config.name); }
            if (config.id) { out.string(out.member(device, "id"), *config.id); }
        }
        if (config.system) { writeParams(out, out.member(root, "system"), *config.system); }
        if (config.loops)
        {
            const auto loops = out.member(root, "loops");
            out.map(loops);
            for (const auto &[label, loop] : *config.loops) { writeParams(out, out.member(loops, label), loop.params); }
        }
        if (config.instances)
        {
            const auto instances = out.member(root, "instances");
            out.map(instances);
            for (const auto &[label, instance] : *config.instances)
            {
                const auto node = out.member(instances, label);
                out.map(node);
                out.string(out.member(node, "type"), instance.type);
                out.string(out.member(node, "loop"), instance.loop);
                if (!instance.params.empty()) { writeParams(out, out.member(node, "params"), instance.params); }
            }
        }
        return out.emit();
    }
    catch (ConfigValidationIssue &issue)
    {
        return std::unexpected(ConfigIssues{std::move(issue)});
    }
}
} // namespace

std::expected<std::string, ConfigIssues> emitConfigYaml(const DeviceConfig &config, std::string_view schema_uri)
{
    if (schema_uri.find_first_of("\r\n") != std::string_view::npos || schema_uri.find('\0') != std::string_view::npos)
    {
        return std::unexpected(ConfigIssues{{"schema", "schema URI must be one line"}});
    }
    auto yaml = emit(config, false);
    if (yaml && !schema_uri.empty())
    {
        yaml->insert(0, "# yaml-language-server: $schema=" + std::string(schema_uri) + '\n');
    }
    return yaml;
}

std::expected<std::string, ConfigIssues> emitConfigJson(const DeviceConfig &config)
{
    return emit(config, true);
}
} // namespace drivelink
