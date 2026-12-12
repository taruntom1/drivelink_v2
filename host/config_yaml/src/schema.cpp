#include "drivelink/config_yaml.hpp"
#include "drivelink/protocol/gen/type_loop.hpp"
#include "drivelink/protocol/gen/type_system.hpp"
#include "emit_tree.hpp"

#include <algorithm>
#include <limits>

namespace drivelink
{
namespace
{
namespace defs = protocol::defs;
using config_yaml::EmitTree;
using Node = ryml::NodeRef;

void types(const EmitTree &out, Node map, std::string_view primary, bool nullable = false)
{
    const auto node = out.member(map, "type");
    if (nullable)
    {
        out.sequence(node);
        out.string(out.element(node), primary);
        out.string(out.element(node), "null");
    }
    else { out.string(node, primary); }
}

void required(const EmitTree &out, Node map, std::initializer_list<std::string_view> names)
{
    const auto list = out.member(map, "required");
    out.sequence(list);
    for (const auto name : names) { out.string(out.element(list), name); }
}

Node properties(const EmitTree &out, Node map)
{
    out.map(map);
    types(out, map, "object");
    out.literal(out.member(map, "additionalProperties"), "false");
    const auto props = out.member(map, "properties");
    out.map(props);
    return props;
}

void label(const EmitTree &out, Node schema, bool nullable = false)
{
    out.map(schema);
    types(out, schema, "string", nullable);
    out.number(out.member(schema, "minLength"), 1);
    out.number(out.member(schema, "maxLength"), 16);
    out.string(out.member(schema, "pattern"), "^[^\\u0000]+$");
}

Node labeledEntries(const EmitTree &out, Node map)
{
    out.map(map);
    types(out, map, "object");
    label(out, out.member(map, "propertyNames"));
    return out.member(map, "additionalProperties");
}

bool flag(const ItemDescriptor &item, defs::ItemFlag value)
{
    return (item.flags & static_cast<uint16_t>(value)) != 0;
}

double bound(const ItemDescriptor &item, uint32_t bits)
{
    return std::visit([](const auto &value) -> double {
        if constexpr (std::is_arithmetic_v<std::decay_t<decltype(value)>>) { return value; }
        else { return value.value; }
    }, decodeValue(item.value_type, bits));
}

void numericSchema(const EmitTree &out, Node node, const ItemDescriptor &item)
{
    const bool gpio = flag(item, defs::ItemFlag::Gpio) || flag(item, defs::ItemFlag::HwUnit); // null names none
    const bool floating = item.value_type == ValueType::F32;
    double min = 0;
    double max = 0;
    switch (item.value_type)
    {
    case ValueType::U8: max = gpio ? defs::kNoGpio - 1 : UINT8_MAX; break;
    case ValueType::U16: max = UINT16_MAX; break;
    case ValueType::U32: max = UINT32_MAX; break;
    case ValueType::I32: min = INT32_MIN; max = INT32_MAX; break;
    case ValueType::F32: max = std::numeric_limits<float>::max(); min = -max; break;
    default: return;
    }
    const auto descriptor_min = item.has_min ? bound(item, item.min_bits) : min;
    const auto descriptor_max = item.has_max ? bound(item, item.max_bits) : max;
    if (std::isfinite(descriptor_min)) { min = std::max(min, descriptor_min); }
    if (std::isfinite(descriptor_max)) { max = std::min(max, descriptor_max); }
    types(out, node, floating ? "number" : "integer", gpio);
    if (floating)
    {
        out.number(out.member(node, "minimum"), min);
        out.number(out.member(node, "maximum"), max);
    }
    else
    {
        out.number(out.member(node, "minimum"), static_cast<int64_t>(min));
        out.number(out.member(node, "maximum"), static_cast<int64_t>(max));
    }
}

void itemSchema(const EmitTree &out, Node node, const ModelItem &item)
{
    const auto &desc = item.descriptor;
    if (desc.value_type == ValueType::Enum && item.enums.empty() && desc.ref.empty() && !desc.isSource())
    {
        out.literal(node, "false");
        return;
    }
    out.map(node);
    if (!desc.description.empty()) { out.string(out.member(node, "description"), desc.description); }
    if (desc.isSource()) { types(out, node, "string", true); }
    else if (!desc.ref.empty()) { label(out, node, true); }
    else if (desc.value_type == ValueType::Bool) { types(out, node, "boolean"); }
    else if (desc.value_type == ValueType::Enum)
    {
        types(out, node, "string");
        const auto choices = out.member(node, "enum");
        out.sequence(choices);
        for (const auto &choice : item.enums) { out.string(out.element(choices), choice.name); }
    }
    else { numericSchema(out, node, desc); }
}

const ModelType *findType(const DeviceSnapshot &snapshot, uint8_t id)
{
    const auto found = snapshot.types.find(id);
    return found == snapshot.types.end() ? nullptr : &found->second;
}

void paramSchema(const EmitTree &out, Node node, const ModelType *type)
{
    const auto params = properties(out, node);
    if (!type) { return; }
    for (const auto &[id, item] : type->items)
    {
        const auto &desc = item.descriptor;
        if (desc.kind != ItemKind::Param || flag(desc, defs::ItemFlag::ReadOnly) ||
            (type->descriptor.type == defs::system::kTypeId && desc.name.starts_with("link.")))
        {
            continue;
        }
        itemSchema(out, out.member(params, desc.name), item);
    }
}

void deviceSchema(const EmitTree &out, Node node)
{
    const auto props = properties(out, node);
    const auto name = out.member(props, "name");
    out.map(name);
    types(out, name, "string");
    out.number(out.member(name, "maxLength"), 16);
    out.string(out.member(name, "pattern"), "^[^\\u0000-\\u001f\\u007f-\\u009f]*$");
    const auto id = out.member(props, "id");
    out.map(id);
    types(out, id, "string");
    out.string(out.member(id, "pattern"), "^[0-9a-f]{12}$");
    out.number(out.member(id, "maxLength"), 12);
}

void instanceSchema(const EmitTree &out, Node node, const DeviceSnapshot &snapshot)
{
    if (std::ranges::none_of(snapshot.types, [](const auto &entry) {
            return entry.first != defs::system::kTypeId && entry.first != defs::loop::kTypeId;
        }))
    {
        out.literal(node, "false");
        return;
    }

    const auto props = properties(out, node);
    required(out, node, {"type", "loop"});
    label(out, out.member(props, "loop"));
    const auto params = out.member(props, "params");
    out.map(params);
    types(out, params, "object");
    const auto type = out.member(props, "type");
    out.map(type);
    types(out, type, "string");
    const auto choices = out.member(type, "enum");
    out.sequence(choices);
    const auto rules = out.member(node, "allOf");
    out.sequence(rules);
    for (const auto &[id, model] : snapshot.types)
    {
        if (id == defs::system::kTypeId || id == defs::loop::kTypeId) { continue; }
        out.string(out.element(choices), model.descriptor.name);
        const auto rule = out.element(rules);
        out.map(rule);
        const auto condition = out.member(rule, "if");
        out.map(condition);
        const auto if_props = out.member(condition, "properties");
        out.map(if_props);
        const auto if_type = out.member(if_props, "type");
        out.map(if_type);
        out.string(out.member(if_type, "const"), model.descriptor.name);
        const auto then = out.member(rule, "then");
        out.map(then);
        const auto then_props = out.member(then, "properties");
        out.map(then_props);
        paramSchema(out, out.member(then_props, "params"), &model);
    }
}
} // namespace

std::string emitConfigSchema(const DeviceSnapshot &snapshot, bool patch)
{
    EmitTree out(true);
    const auto root = out.root();
    const auto props = properties(out, root);
    out.string(out.member(root, "$schema"), "https://json-schema.org/draft/2020-12/schema");
    out.string(out.member(root, "$comment"), "descriptor_hash=" + std::to_string(snapshot.info.descriptor_hash));
    if (patch) { required(out, root, {"version"}); }
    else { required(out, root, {"version", "loops", "instances"}); }
    const auto version = out.member(props, "version");
    out.map(version);
    types(out, version, "integer");
    out.number(out.member(version, "const"), 1);
    deviceSchema(out, out.member(props, "device"));
    paramSchema(out, out.member(props, "system"), findType(snapshot, defs::system::kTypeId));
    paramSchema(out, labeledEntries(out, out.member(props, "loops")), findType(snapshot, defs::loop::kTypeId));
    instanceSchema(out, labeledEntries(out, out.member(props, "instances")), snapshot);
    return out.emit();
}
} // namespace drivelink
