#include "drivelink/config.hpp"
#include "drivelink/protocol/core_codec.hpp"
#include "config_internal.hpp"
#include "drivelink/protocol/gen/type_loop.hpp"
#include "drivelink/protocol/gen/type_system.hpp"
#include <algorithm>
#include <cmath>
#include <limits>
#include <set>
#include <string_view>

namespace drivelink
{
namespace
{
namespace defs = protocol::defs;

bool hasFlag(const ItemDescriptor &item, defs::ItemFlag flag)
{
    return (item.flags & static_cast<uint16_t>(flag)) != 0;
}

// A GPIO or a peripheral unit (D-87): a u8 whose 0xFF names none, written
// `null` in a config file.
static_assert(defs::kNoGpio == defs::kNoUnit);
bool noneable(const ItemDescriptor &item)
{
    return hasFlag(item, defs::ItemFlag::Gpio) || hasFlag(item, defs::ItemFlag::HwUnit);
}

bool writable(const ItemDescriptor &item)
{
    return item.kind == ItemKind::Param && !hasFlag(item, defs::ItemFlag::ReadOnly);
}

bool linked(const ItemDescriptor &item)
{
    return !item.ref.empty() || item.isSource();
}

bool signalOrInput(const ItemDescriptor &item)
{
    return item.kind == ItemKind::Signal || item.kind == ItemKind::Input;
}

const ModelType *findType(const DeviceSnapshot &snapshot, uint8_t id)
{
    const auto it = snapshot.types.find(id);
    return it == snapshot.types.end() ? nullptr : &it->second;
}

const ModelType *findType(const DeviceSnapshot &snapshot, std::string_view name)
{
    const auto it = std::ranges::find_if(snapshot.types, [name](const auto &entry) {
        return entry.second.descriptor.name == name;
    });
    return it == snapshot.types.end() ? nullptr : &it->second;
}

const ModelItem *findItem(const ModelType &type, std::string_view name)
{
    const auto it = std::ranges::find_if(type.items, [name](const auto &entry) {
        return entry.second.descriptor.name == name;
    });
    return it == type.items.end() ? nullptr : &it->second;
}

std::string entryPath(bool loop, std::string_view label)
{
    return std::string(loop ? "loops." : "instances.") + std::string(label);
}

bool validLabel(std::string label)
{
    if (label.empty() || label.find('\0') != std::string::npos)
    {
        return false;
    }
    // Labels allow C0/C1 controls other than NUL. Substitute only these valid
    // code points before using the existing byte-length and UTF-8 check.
    for (size_t i = 0; i < label.size(); ++i)
    {
        const auto ch = static_cast<uint8_t>(label[i]);
        if (ch < 0x20 || ch == 0x7F)
        {
            label[i] = ' ';
        }
        else if (ch == 0xC2 && i + 1 < label.size())
        {
            const auto next = static_cast<uint8_t>(label[i + 1]);
            if (next >= 0x80 && next <= 0x9F)
            {
                label[++i] = static_cast<char>(0xA0);
            }
        }
    }
    return protocol::validDeviceName(label);
}

using Labels = std::map<std::string, const ModelInstance *>;

Labels indexLabels(const ModelLayout &layout, ConfigIssues &issues)
{
    Labels labels;
    for (const auto &[key, record] : layout)
    {
        const auto &label = record.instance.label;
        if (!labels.emplace(label, &record).second)
        {
            issues.push_back({entryPath(key.first == defs::loop::kTypeId, label), "duplicate device label"});
        }
    }
    return labels;
}

std::optional<InstanceKey> bindingKey(const ItemDescriptor &item, uint32_t bits)
{
    if (bits != 0)
    {
        if (item.isSource())
        {
            return InstanceKey{defs::sourceRefType(bits), defs::sourceRefInstance(bits)};
        }
        if (!item.ref.empty() && defs::isWiringRef(bits))
        {
            return InstanceKey{defs::wiringRefType(bits), defs::wiringRefInstance(bits)};
        }
    }
    return std::nullopt;
}

std::optional<ConfigScalar> readScalar(const DeviceSnapshot &snapshot, const ModelLayout &layout,
                                       const ModelItem &item, uint32_t bits)
{
    const auto &desc = item.descriptor;
    if (linked(desc))
    {
        if (bits == 0) { return ConfigScalar{std::monostate{}}; }
        const auto key = bindingKey(desc, bits);
        if (!key) { return std::nullopt; }
        const auto target = layout.find(*key);
        if (target == layout.end()) { return std::nullopt; }
        const auto &label = target->second.instance.label;
        if (!desc.isSource()) { return ConfigScalar{label}; }
        const auto *type = findType(snapshot, key->first);
        if (!type) { return std::nullopt; }
        const auto signal = type->items.find(defs::sourceRefId(bits));
        if (signal == type->items.end() || !signalOrInput(signal->second.descriptor))
        {
            return std::nullopt;
        }
        return ConfigScalar{label + "." + signal->second.descriptor.name};
    }
    if (noneable(desc) && bits == defs::kNoGpio)
    {
        return ConfigScalar{std::monostate{}};
    }
    const auto value = decodeValue(desc.value_type, bits);
    return std::visit([&](const auto &scalar) -> std::optional<ConfigScalar> {
        using T = std::decay_t<decltype(scalar)>;
        if constexpr (std::is_same_v<T, EnumValue>)
        {
            const auto match = std::ranges::find(item.enums, scalar.value, &EnumEntry::value);
            return match == item.enums.end() ? std::nullopt : std::optional<ConfigScalar>{match->name};
        }
        else if constexpr (std::is_same_v<T, float>) { return ConfigScalar{static_cast<double>(scalar)}; }
        else if constexpr (std::is_same_v<T, bool>) { return ConfigScalar{scalar}; }
        else if constexpr (std::is_signed_v<T>) { return ConfigScalar{static_cast<int64_t>(scalar)}; }
        else { return ConfigScalar{static_cast<uint64_t>(scalar)}; }
    }, value);
}

// Try every label boundary. Both the label and the item can contain dots.
struct NamedBinding
{
    std::string label;
    const ItemDescriptor *item = nullptr;
};

using TypesByLabel = std::map<std::string, const ModelType *>;

std::vector<NamedBinding> sourceMatches(const TypesByLabel &types, const std::string &name)
{
    std::vector<NamedBinding> matches;
    for (auto dot = name.find('.'); dot != std::string::npos; dot = name.find('.', dot + 1))
    {
        const auto target = types.find(name.substr(0, dot));
        if (target == types.end()) { continue; }
        const auto *item = findItem(*target->second, std::string_view(name).substr(dot + 1));
        if (item && signalOrInput(item->descriptor))
        {
            matches.push_back({target->first, &item->descriptor});
        }
    }
    return matches;
}

std::string ambiguousSource(const std::vector<NamedBinding> &matches)
{
    std::string message = "ambiguous source. Matches";
    for (const auto &match : matches)
    {
        message += " '" + match.label + "' (item '" + match.item->name + "')";
    }
    return message;
}

std::optional<uint32_t> rawParam(const std::map<uint16_t, Value> &params, uint16_t id)
{
    const auto it = params.find(id);
    return it == params.end() ? std::nullopt : std::optional{valueBits(it->second)};
}

std::optional<uint32_t> systemParam(const DeviceSnapshot &snapshot, const ItemDescriptor &item, bool pending)
{
    const auto &params = pending && hasFlag(item, defs::ItemFlag::RebootRequired)
        ? snapshot.pending_system_params : snapshot.system_params;
    return rawParam(params, item.id);
}

std::optional<double> number(const ConfigScalar &value, bool allow_fraction)
{
    if (const auto *v = std::get_if<int64_t>(&value)) { return static_cast<double>(*v); }
    if (const auto *v = std::get_if<uint64_t>(&value)) { return static_cast<double>(*v); }
    if (allow_fraction)
    {
        if (const auto *v = std::get_if<double>(&value); v && std::isfinite(*v)) { return *v; }
    }
    return std::nullopt;
}

std::expected<uint32_t, std::string> encodeScalar(const ModelItem &item, const ConfigScalar &value)
{
    const auto &desc = item.descriptor;
    if (desc.value_type == ValueType::Bool)
    {
        if (const auto *v = std::get_if<bool>(&value)) { return valueBits(*v); }
        return std::unexpected("expected a boolean");
    }
    if (desc.value_type == ValueType::Enum)
    {
        const auto *name = std::get_if<std::string>(&value);
        if (name && std::ranges::find(item.enums, *name, &EnumEntry::name) != item.enums.end())
        {
            return parseValue(desc, *name, item.enums);
        }
        return std::unexpected("expected a discovered enum name");
    }
    const bool gpio = noneable(desc);
    if (gpio && std::holds_alternative<std::monostate>(value)) { return defs::kNoGpio; }
    const auto numeric = number(value, desc.value_type == ValueType::F32);
    if (!numeric)
    {
        return std::unexpected(desc.value_type == ValueType::F32 ? "expected a finite number" : "expected an integer");
    }
    double min = 0, max = 0;
    switch (desc.value_type)
    {
    case ValueType::U8: max = gpio ? defs::kNoGpio - 1 : UINT8_MAX; break;
    case ValueType::U16: max = UINT16_MAX; break;
    case ValueType::U32: max = UINT32_MAX; break;
    case ValueType::I32: min = INT32_MIN; max = INT32_MAX; break;
    case ValueType::F32: max = std::numeric_limits<float>::max(); min = -max; break;
    default: return std::unexpected("unsupported parameter type");
    }
    if (*numeric < min || *numeric > max) { return std::unexpected("value is outside the scalar type range"); }
    const auto bound = [&](uint32_t bits) {
        return std::visit([](auto v) -> double {
            if constexpr (std::is_same_v<decltype(v), EnumValue>) { return v.value; }
            else { return static_cast<double>(v); }
        }, decodeValue(desc.value_type, bits));
    };
    if (desc.has_min && *numeric < bound(desc.min_bits)) { return std::unexpected("value is below the descriptor minimum"); }
    if (desc.has_max && *numeric > bound(desc.max_bits)) { return std::unexpected("value exceeds the descriptor maximum"); }
    if (desc.value_type == ValueType::F32) { return valueBits(static_cast<float>(*numeric)); }
    if (desc.value_type == ValueType::I32) { return valueBits(static_cast<int32_t>(*numeric)); }
    return static_cast<uint32_t>(*numeric);
}

void checkInputHeader(const DeviceSnapshot &snapshot, const DeviceConfig &config,
                      const ConfigOptions &options, ConfigIssues &issues)
{
    if (config.version != 1) { issues.push_back({"version", "expected version 1"}); }
    if (config.name && !protocol::validDeviceName(*config.name))
    {
        issues.push_back({"device.name", "expected at most 16 UTF-8 bytes without control characters"});
    }
    if (config.id)
    {
        if (config.id->empty() || config.id->size() % 2 != 0 ||
            config.id->size() > 2 * protocol::kMaxDeviceIdBytes ||
            config.id->find_first_not_of("0123456789abcdef") != std::string::npos)
        {
            issues.push_back({"device.id", "expected 1–16 bytes in lowercase hexadecimal"});
        }
        else if (!options.force_device && *config.id != hex(snapshot.info.device_id))
        {
            issues.push_back({"device.id", "device ID mismatch. Use --force-device to override"});
        }
    }
    if (!options.patch && !config.loops) { issues.push_back({"loops", "required in full mode"}); }
    if (!options.patch && !config.instances) { issues.push_back({"instances", "required in full mode"}); }
}

const ModelType *moduleType(const DeviceSnapshot &snapshot, const std::string &name)
{
    const auto *type = findType(snapshot, name);
    if (!type || type->descriptor.type == defs::system::kTypeId || type->descriptor.type == defs::loop::kTypeId)
    {
        return nullptr;
    }
    return type;
}

const ModelItem *checkDeclaredParam(const ModelType &type, const std::string &name,
                                    const std::string &path, ConfigIssues &issues)
{
    if (type.descriptor.type == defs::system::kTypeId && name.starts_with("link."))
    {
        issues.push_back({path, "use set, save, reboot and link-confirm for serial link settings"});
        return nullptr;
    }
    const auto *item = findItem(type, name);
    if (!item || !writable(item->descriptor))
    {
        issues.push_back({path, "expected a writable parameter name"});
        return nullptr;
    }
    return item;
}

void checkInputParams(const ModelType &type, const ConfigParams &params,
                      const std::string &prefix, ConfigIssues &issues)
{
    for (const auto &[name, value] : params)
    {
        const auto path = value.path.empty() ? prefix + name : value.path;
        const auto *item = checkDeclaredParam(type, name, path, issues);
        if (!item) { continue; }
        if (!linked(item->descriptor))
        {
            const auto encoded = encodeScalar(*item, value.value);
            if (!encoded) { issues.push_back({path, encoded.error()}); }
        }
        else if (!std::holds_alternative<std::monostate>(value.value))
        {
            const auto *text = std::get_if<std::string>(&value.value);
            if (item->descriptor.isSource())
            {
                const auto dot = text ? text->find('.', 1) : std::string::npos;
                if (dot == std::string::npos || dot + 1 == text->size())
                {
                    issues.push_back({path, "expected a source name or null"});
                }
            }
            else if (!text || !validLabel(*text))
            {
                issues.push_back({path, "expected an instance label or null"});
            }
        }
    }
}

struct Param
{
    uint32_t bits = 0;
    std::optional<NamedBinding> binding;
    ConfigScalar scalar;
    std::string path;
};
using Params = std::map<uint16_t, Param>;

struct Node
{
    const ModelType &type;
    const ModelInstance *before;
    const ConfigParams *declared;
    std::string loop;
    std::string path;
    bool replace;
    Params params;

    bool isLoop() const { return type.descriptor.type == defs::loop::kTypeId; }
    bool isNew() const { return !before || replace; }
    ConfigAddress address(const std::string &label) const
    {
        return {type.descriptor.type, isNew() ? std::nullopt : std::optional{before->instance.instance}, label};
    }
};
using Nodes = std::map<std::string, Node>;

std::string previousLoop(const ModelLayout &view, const ModelInstance &entry)
{
    const auto loop = view.find({defs::loop::kTypeId, entry.instance.loop});
    return loop == view.end() ? std::string{} : loop->second.instance.label;
}

ConfigAddress oldAddress(const ModelInstance &entry)
{
    return {entry.instance.type, entry.instance.instance, entry.instance.label};
}

using Graph = std::map<std::string, std::vector<std::string>>;

bool reaches(const Graph &edges, const std::string &first, const std::string &last)
{
    std::set<std::string> seen;
    std::vector<std::string> stack{first};
    while (!stack.empty())
    {
        const auto current = std::move(stack.back());
        stack.pop_back();
        if (current == last) { return true; }
        if (!seen.insert(current).second) { continue; }
        const auto next = edges.find(current);
        if (next != edges.end()) { stack.insert(stack.end(), next->second.begin(), next->second.end()); }
    }
    return false;
}

struct Planner
{
    const DeviceSnapshot &snapshot;
    const DeviceConfig &config;
    const ConfigOptions &options;
    ConfigIssues issues;
    Labels baseline;
    Nodes nodes;
    TypesByLabel types;
    Params system;
    ConfigPlan plan;

    Planner(const DeviceSnapshot &snapshot, const DeviceConfig &config, const ConfigOptions &options)
        : snapshot(snapshot), config(config), options(options), baseline(indexLabels(snapshot.pending, issues))
    {}

    void addNode(const std::string &label, const ModelType &type, const ConfigParams *declared, std::string loop);
    void buildLayout();
    void fillParams(const ModelType &type, const ConfigParams *declared, const Node *node, Params &params);
    void checkLayout();
    void makeOperations();
};

void Planner::addNode(const std::string &label, const ModelType &type, const ConfigParams *declared, std::string loop)
{
    const auto old = baseline.find(label);
    const auto *before = old == baseline.end() ? nullptr : old->second;
    const bool is_loop = type.descriptor.type == defs::loop::kTypeId;
    const auto path = entryPath(is_loop, label);
    if (!validLabel(label)) { issues.push_back({path, "expected 1–16 valid non-NUL UTF-8 bytes"}); }
    const bool replace = before && (before->instance.type != type.descriptor.type ||
                                    (!is_loop && previousLoop(snapshot.pending, *before) != loop));
    if (!nodes.emplace(label, Node{type, before, declared, std::move(loop), path, replace, {}}).second)
    {
        issues.push_back({path, "label is already declared for a loop or instance"});
    }
    types.emplace(label, &type);
}

void Planner::buildLayout()
{
    checkInputHeader(snapshot, config, options, issues);
    if (config.loops)
    {
        const auto *loop_type = findType(snapshot, defs::loop::kTypeId);
        for (const auto &[label, loop] : *config.loops)
        {
            if (loop_type) { addNode(label, *loop_type, &loop.params, {}); }
            else { issues.push_back({entryPath(true, label), "device has no loop descriptor"}); }
        }
    }
    if (config.instances)
    {
        for (const auto &[label, instance] : *config.instances)
        {
            const auto *type = moduleType(snapshot, instance.type);
            if (!type)
            {
                issues.push_back({entryPath(false, label) + ".type", "expected a discovered module type"});
                continue;
            }
            addNode(label, *type, &instance.params, instance.loop);
        }
    }
    if (options.patch)
    {
        for (const auto &[label, entry] : baseline)
        {
            const bool loop = entry->instance.type == defs::loop::kTypeId;
            if (const auto node = nodes.find(label); node != nodes.end())
            {
                if (loop != node->second.isLoop())
                {
                    issues.push_back({node->second.path, "label belongs to an inherited layout entry"});
                }
                continue;
            }
            const auto *type = findType(snapshot, entry->instance.type);
            if (type) { addNode(label, *type, nullptr, previousLoop(snapshot.pending, *entry)); }
            else { issues.push_back({entryPath(loop, label), "missing device type descriptor"}); }
        }
    }
}

void Planner::fillParams(const ModelType &type, const ConfigParams *declared, const Node *node, Params &params)
{
    const std::string prefix = node ? node->path + (node->isLoop() ? "." : ".params.") : "system.";
    if (declared)
    {
        for (const auto &[name, value] : *declared)
        {
            const auto path = value.path.empty() ? prefix + name : value.path;
            checkDeclaredParam(type, name, path, issues);
        }
    }
    for (const auto &[id, item] : type.items)
    {
        const auto &desc = item.descriptor;
        if (!writable(desc) || (!node && desc.name.starts_with("link."))) { continue; }

        const ConfigValue *input = nullptr;
        if (declared)
        {
            const auto val = declared->find(desc.name);
            if (val != declared->end()) { input = &val->second; }
        }
        const bool reset = declared && options.reset_defaults;
        std::optional<uint32_t> preserved;
        if (!input && !reset)
        {
            if (!node) { preserved = systemParam(snapshot, desc, true); }
            else if (node->before && node->before->instance.type == type.descriptor.type)
            {
                preserved = rawParam(node->before->params, id);
            }
        }
        const auto path = input && !input->path.empty() ? input->path : prefix + desc.name;
        const auto invalid = [&](std::string message) { issues.push_back({path, std::move(message)}); };
        auto scalar = input ? std::optional{input->value}
                            : readScalar(snapshot, snapshot.pending, item, preserved.value_or(desc.default_bits));
        if (!scalar)
        {
            invalid("stored value cannot be represented. Supply an explicit value");
            continue;
        }
        Param param{0, std::nullopt, *scalar, path};
        if (!linked(desc))
        {
            // Preserve already-typed values and descriptor defaults exactly.
            if (!input)
            {
                param.bits = preserved.value_or(desc.default_bits);
            }
            else if (const auto encoded = encodeScalar(item, *scalar))
            {
                param.bits = *encoded;
                param.scalar = *readScalar(snapshot, snapshot.pending, item, *encoded);
            }
            else
            {
                invalid(encoded.error());
                continue;
            }
        }
        else if (!std::holds_alternative<std::monostate>(*scalar))
        {
            const auto *text = std::get_if<std::string>(&*scalar);
            if (!text || !node)
            {
                invalid(desc.isSource() ? "expected a source name or null" : "expected an instance label or null");
                continue;
            }
            if (desc.isSource())
            {
                const auto matches = sourceMatches(types, *text);
                if (matches.size() > 1)
                {
                    invalid(ambiguousSource(matches));
                    continue;
                }
                if (matches.empty())
                {
                    invalid("unknown source '" + *text + "'. Supply a valid target or null");
                    continue;
                }
                if (preserved)
                {
                    const auto key = bindingKey(desc, *preserved);
                    const auto &old = snapshot.pending.at(*key).instance;
                    if (matches.front().label != old.label)
                    {
                        invalid("omitted source would lose target '" + old.label + "'. Supply a new target or null");
                        continue;
                    }
                }
                const auto *sample = findItem(type, desc.name + ".value");
                if (!sample || sample->descriptor.kind != ItemKind::Signal ||
                    sample->descriptor.value_type != matches.front().item->value_type)
                {
                    invalid("source value type does not match the discovered sample type");
                    continue;
                }
                param.binding = matches.front();
            }
            else
            {
                const auto target = nodes.find(*text);
                if (target == nodes.end())
                {
                    invalid("unknown ref target '" + *text + "'. Supply a valid target or null");
                    continue;
                }
                if (target->second.isLoop() ||
                    !defs::inCategory(target->second.type.descriptor.name.c_str(), desc.ref.c_str()))
                {
                    invalid("ref target must be a module in category '" + desc.ref + "'");
                    continue;
                }
                if (target->second.loop != node->loop)
                {
                    invalid("ref target must run in the same loop");
                    continue;
                }
                param.binding = NamedBinding{*text};
            }
        }
        params.emplace(id, std::move(param));
    }
}

void Planner::checkLayout()
{
    const auto checkCount = [&](uint16_t id, size_t used, const char *section) {
        if (const auto limit = system.find(id); limit != system.end() && used > limit->second.bits)
        {
            issues.push_back({section, "layout exceeds the effective device limit of " + std::to_string(limit->second.bits)});
        }
    };
    const auto loops = std::ranges::count_if(nodes, [](const auto &entry) { return entry.second.isLoop(); });
    checkCount(defs::system::kLimitsLoops, static_cast<size_t>(loops), "loops");
    checkCount(defs::system::kLimitsInstances, nodes.size() - static_cast<size_t>(loops), "instances");
    std::map<uint32_t, std::string> pins;
    if (!snapshot.info.usbLink()) {
        for (const auto id : {defs::system::kLinkTxPin, defs::system::kLinkRxPin}) {
            for (const auto *params : {&snapshot.system_params, &snapshot.pending_system_params}) {
                const auto pin = rawParam(*params, id);
                if (pin && *pin != defs::kNoGpio) { pins.emplace(*pin, "the serial link"); }
            }
        }
    }
    Graph refs, ticks;
    const auto *board = snapshot.info.matchingBoard();
    for (const auto &[label, node] : nodes)
    {
        if (!node.isLoop())
        {
            const auto loop = nodes.find(node.loop);
            if (loop == nodes.end() || !loop->second.isLoop())
            {
                issues.push_back({node.path + ".loop", "expected a loop in the desired layout"});
            }
            else
            {
                const auto rate = loop->second.params.find(defs::loop::kRealtime);
                const auto loop_class = rate != loop->second.params.end() && rate->second.bits
                    ? defs::LoopClass::Realtime : defs::LoopClass::NonRealtime;
                if ((node.type.descriptor.loop_mask & static_cast<uint8_t>(loop_class)) == 0)
                {
                    issues.push_back({node.path + ".loop", "module type is incompatible with the loop's realtime setting"});
                }
            }
        }
        for (const auto &[id, param] : node.params)
        {
            const auto &desc = node.type.items.at(id).descriptor;
            if (hasFlag(desc, defs::ItemFlag::Gpio) && param.bits != defs::kNoGpio)
            {
                const bool pin_unchanged = !node.isNew() &&
                    rawParam(node.before->params, id).value_or(desc.default_bits) == param.bits;
                if (!board && !pin_unchanged && snapshot.info.protocol_version == protocol::core_wire::kVersion)
                {
                    issues.push_back({param.path, "pin planning requires a matching board capability table"});
                }
                const auto [claim, inserted] = pins.emplace(param.bits, param.path);
                if (!inserted)
                {
                    issues.push_back({param.path, "GPIO " + std::to_string(param.bits) + " is claimed by " + claim->second});
                }
            }
            if (!param.binding) { continue; }
            const auto &target = param.binding->label;
            if (desc.isSource())
            {
                const auto &producer = nodes.at(target);
                const auto &producer_loop = producer.isLoop() ? target : producer.loop;
                if (producer_loop == node.loop) { ticks[target].push_back(label); }
            }
            else
            {
                refs[label].push_back(target);
                if (hasFlag(desc, defs::ItemFlag::RefTicksAfter)) { ticks[label].push_back(target); }
                else { ticks[target].push_back(label); }
            }
        }
    }
    for (const auto &[graph, name] : {std::pair{&refs, "wiring dependency"}, std::pair{&ticks, "tick order"}})
    {
        for (const auto &[from, targets] : *graph)
        {
            if (std::ranges::any_of(targets, [&](const auto &to) { return reaches(*graph, to, from); }))
            {
                issues.push_back({nodes.at(from).path, std::string(name) + " cycle"});
            }
        }
    }
}

struct RemovalEdge
{
    std::string from, to;
    std::optional<uint16_t> source_item;
};

std::vector<RemovalEdge> removalEdges(const DeviceSnapshot &snapshot, const Labels &removed)
{
    std::vector<RemovalEdge> edges;
    for (const auto &[label, from] : removed)
    {
        const auto *type = findType(snapshot, from->instance.type);
        if (!type) { continue; }
        const auto loop = previousLoop(snapshot.pending, *from);
        if (from->instance.type != defs::loop::kTypeId && removed.contains(loop))
        {
            edges.push_back({label, loop, std::nullopt});
        }
        for (const auto &[id, item] : type->items)
        {
            const auto key = bindingKey(item.descriptor, rawParam(from->params, id).value_or(0));
            if (!key) { continue; }
            const auto target = snapshot.pending.find(*key);
            if (target == snapshot.pending.end()) { continue; }
            const auto &to = target->second.instance.label;
            if (to != label && removed.contains(to))
            {
                edges.push_back({label, to, item.descriptor.isSource() ? std::optional{id} : std::nullopt});
            }
        }
    }
    return edges;
}

void orderRemovals(const DeviceSnapshot &snapshot, Labels removed, ConfigPlan &plan, ConfigIssues &issues)
{
    auto edges = removalEdges(snapshot, removed);
    while (!removed.empty())
    {
        const auto unreferenced = [&](const auto &entry) {
            return std::ranges::none_of(edges, [&](const auto &edge) { return edge.to == entry.first; });
        };
        auto next = std::ranges::find_if(removed, [&](const auto &entry) {
            return entry.second->instance.type != defs::loop::kTypeId && unreferenced(entry);
        });
        if (next == removed.end()) { next = std::ranges::find_if(removed, unreferenced); }
        if (next != removed.end())
        {
            plan.operations.emplace_back(ConfigRemove{oldAddress(*next->second)});
            std::erase_if(edges, [&](const auto &edge) { return edge.from == next->first; });
            removed.erase(next);
            continue;
        }

        // Sources may legally form a cross-loop cycle. Clear an edge within
        // that cycle before attempting the next removal.
        Graph graph;
        for (const auto &edge : edges) { graph[edge.from].push_back(edge.to); }
        const auto cycle = std::ranges::find_if(edges, [&](const auto &edge) {
            return edge.source_item && reaches(graph, edge.to, edge.from);
        });
        if (cycle == edges.end())
        {
            const auto &[label, node] = *removed.begin();
            issues.push_back({entryPath(node->instance.type == defs::loop::kTypeId, label),
                              "cannot order removals because the existing layout contains a ref cycle"});
            return;
        }
        plan.operations.emplace_back(ConfigWrite{oldAddress(*removed.at(cycle->from)), *cycle->source_item,
                                                 uint32_t{0}, ConfigWriteDomain::Pending, ConfigWritePhase::Clear, {}});
        edges.erase(cycle);
    }
}

ConfigBinding resolvedBinding(const Nodes &nodes, const NamedBinding &binding)
{
    return {nodes.at(binding.label).address(binding.label),
            binding.item ? std::optional{binding.item->id} : std::nullopt};
}

bool equalParam(const Nodes &nodes, const Param &param, uint32_t before)
{
    if (!param.binding) { return param.bits == before; }
    const auto target = resolvedBinding(nodes, *param.binding);
    if (!target.target.instance) { return false; }
    const auto type = target.target.type;
    const auto instance = *target.target.instance;
    return before == (target.item ? defs::sourceRef(type, instance, *target.item) : defs::wiringRef(type, instance));
}

ConfigLayoutChange layoutChange(const ModelLayout &view, const std::string &label, const Node &node)
{
    ConfigLayoutChange change{ConfigLayoutAction::Update, label, {}, node.type.descriptor.name, {}, {}, {}};
    if (!node.isLoop()) { change.after_loop = node.loop; }
    if (!node.before) { change.action = ConfigLayoutAction::Add; }
    else
    {
        if (node.replace) { change.action = ConfigLayoutAction::Replace; }
        if (node.before->instance.type != defs::loop::kTypeId)
        {
            change.before_loop = previousLoop(view, *node.before);
        }
    }
    return change;
}

bool differentPendingRecord(const Node &node, const ModelInstance &configured)
{
    if (node.isNew() || configured.instance.label != node.before->instance.label ||
        configured.instance.loop != node.before->instance.loop) { return true; }
    // GET_PENDING uses the live values for records with a configured origin.
    return std::ranges::any_of(node.params, [&](const auto &entry) {
        const auto id = entry.first;
        return !hasFlag(node.type.items.at(id).descriptor, defs::ItemFlag::RebootRequired) &&
            rawParam(configured.params, id) != rawParam(node.before->params, id);
    });
}

void Planner::makeOperations()
{
    const ConfigAddress system_address{defs::system::kTypeId, uint8_t{0}, {}};
    std::vector<ConfigOperation> pending_system, pending_modules, live;
    if (const auto *type = findType(snapshot, defs::system::kTypeId))
    {
        for (const auto &[id, param] : system)
        {
            const auto &item = type->items.at(id);
            const auto &desc = item.descriptor;
            const auto before = systemParam(snapshot, desc, true).value_or(desc.default_bits);
            if (param.bits == before) { continue; }
            plan.diff.system.push_back({desc.name, readScalar(snapshot, snapshot.pending, item, before), param.scalar});
            const bool pending = hasFlag(desc, defs::ItemFlag::RebootRequired);
            const bool raise = pending && desc.name.starts_with("limits.") && param.bits > before;
            auto &ops = !pending ? live : raise ? plan.operations : pending_system;
            ops.emplace_back(ConfigWrite{system_address, id, param.bits,
                                          pending ? ConfigWriteDomain::Pending : ConfigWriteDomain::System,
                                          !pending ? ConfigWritePhase::ApplyLive : raise ? ConfigWritePhase::RaiseLimits
                                                                                          : ConfigWritePhase::StageSystem,
                                          {}});
        }
    }

    Labels removed;
    std::set<InstanceKey> occupied;
    for (const auto &[label, before] : baseline)
    {
        const auto node = nodes.find(label);
        if (node == nodes.end() || node->second.replace)
        {
            removed.emplace(label, before);
        }
        else
        {
            occupied.emplace(before->instance.type, before->instance.instance);
        }
        if (node != nodes.end()) { continue; }
        const bool loop = before->instance.type == defs::loop::kTypeId;
        ConfigLayoutChange change{ConfigLayoutAction::Remove, label, {}, {}, {}, {}, {}};
        if (const auto *type = findType(snapshot, before->instance.type))
        {
            change.before_type = type->descriptor.name;
        }
        if (!loop) { change.before_loop = previousLoop(snapshot.pending, *before); }
        (loop ? plan.diff.loops : plan.diff.instances).push_back(std::move(change));
    }

    using ParamKey = std::pair<std::string, uint16_t>;
    std::map<uint32_t, ParamKey> desired_pins;
    for (const auto &[label, node] : nodes)
    {
        for (const auto &[id, param] : node.params)
        {
            if (hasFlag(node.type.items.at(id).descriptor, defs::ItemFlag::Gpio) && param.bits != defs::kNoGpio)
            {
                desired_pins.emplace(param.bits, ParamKey{label, id});
            }
        }
    }
    std::map<ParamKey, uint32_t> cleared;
    for (const auto &[label, node] : nodes)
    {
        if (node.isNew()) { continue; }
        const auto beforeBits = [&](uint16_t id) {
            return rawParam(node.before->params, id).value_or(node.type.items.at(id).descriptor.default_bits);
        };
        // A unit that changes on a main-board peripheral entry (one with Gpio
        // params) is cleared first with the entry's pins: the device refuses a
        // pin without its unit (UnitRequired), and another entry may take the
        // old unit (D-87). Aux channel types carry no Gpio-flagged params (their
        // pins are checked per node against the aux board), so their unit
        // changes stage directly without clearing.
        const bool has_gpio = std::ranges::any_of(node.params, [&](const auto &entry) {
            return hasFlag(node.type.items.at(entry.first).descriptor, defs::ItemFlag::Gpio);
        });
        const bool unit_changes = has_gpio && std::ranges::any_of(node.params, [&](const auto &entry) {
            const auto bits = beforeBits(entry.first);
            return hasFlag(node.type.items.at(entry.first).descriptor, defs::ItemFlag::HwUnit) &&
                   bits != defs::kNoUnit && !equalParam(nodes, entry.second, bits);
        });
        for (const auto &[id, param] : node.params)
        {
            const auto &desc = node.type.items.at(id).descriptor;
            const auto bits = beforeBits(id);
            const auto pin = desired_pins.find(bits);
            const bool moved_pin = hasFlag(desc, defs::ItemFlag::Gpio) && pin != desired_pins.end() &&
                                   pin->second != ParamKey{label, id} && bits != defs::kNoGpio;
            const bool unit_cleared = unit_changes && noneable(desc) && bits != defs::kNoGpio;
            // Removing old edges first makes each later link write a subset
            // of the final wiring graph. This also unblocks removals.
            const bool changed_link = linked(desc) && bits != 0 && !equalParam(nodes, param, bits);
            if (moved_pin || unit_cleared || changed_link)
            {
                const uint32_t clear = moved_pin || unit_cleared ? defs::kNoGpio : 0;
                cleared.emplace(ParamKey{label, id}, clear);
                plan.operations.emplace_back(ConfigWrite{node.address(label), id, clear, ConfigWriteDomain::Pending,
                                                         ConfigWritePhase::Clear, {}});
            }
        }
    }
    orderRemovals(snapshot, std::move(removed), plan, issues);

    // Predict the first free address in the same order as the adds. The
    // operations still use symbolic addresses and consume the firmware's reply.
    for (const bool loops : {true, false})
    {
        for (const auto &[label, node] : nodes)
        {
            if (node.isLoop() != loops) { continue; }
            auto change = layoutChange(snapshot.pending, label, node);
            if (node.before)
            {
                if (const auto *type = findType(snapshot, node.before->instance.type))
                {
                    change.before_type = type->descriptor.name;
                }
            }
            const auto address = node.address(label);
            const ModelInstance *configured = nullptr;
            if (node.isNew())
            {
                unsigned instance = 0;
                while (instance < 255 && occupied.contains({address.type, static_cast<uint8_t>(instance)}))
                {
                    ++instance;
                }
                if (instance == 255)
                {
                    issues.push_back({node.path, "no available instance ID for this type"});
                    continue;
                }
                const InstanceKey key{address.type, static_cast<uint8_t>(instance)};
                occupied.insert(key);
                const auto existing = snapshot.configured.find(key);
                if (existing != snapshot.configured.end()) { configured = &existing->second; }
                plan.operations.emplace_back(ConfigAdd{address, loops ? std::nullopt
                    : std::optional{nodes.at(node.loop).address(node.loop)}});
            }
            else
            {
                const auto existing = snapshot.configured.find({address.type, *address.instance});
                if (existing != snapshot.configured.end()) { configured = &existing->second; }
            }

            const bool different_record = configured && differentPendingRecord(node, *configured);
            for (const auto &[id, param] : node.params)
            {
                const auto &item = node.type.items.at(id);
                const auto &desc = item.descriptor;
                std::optional<uint32_t> before;
                if (node.before && node.before->instance.type == address.type)
                {
                    before = rawParam(node.before->params, id);
                }
                const auto original = before.value_or(desc.default_bits);
                if (!equalParam(nodes, param, original))
                {
                    auto old_value = before ? readScalar(snapshot, snapshot.pending, item, *before) : std::nullopt;
                    if (old_value != param.scalar)
                    {
                        change.params.push_back({desc.name, std::move(old_value), param.scalar});
                    }
                }
                const auto clear = cleared.find({label, id});
                const auto current = node.isNew() ? desc.default_bits
                    : clear != cleared.end() ? clear->second : original;
                if (equalParam(nodes, param, current)) { continue; }

                const bool reboot_param = hasFlag(desc, defs::ItemFlag::RebootRequired);
                if (!reboot_param && different_record)
                {
                    issues.push_back({param.path, "pending entry reuses a configured ID. Stage the layout with live values "
                                                  "at defaults, reboot, then apply the live values"});
                    continue;
                }
                const bool pending = reboot_param || !configured;
                const auto phase = !pending ? ConfigWritePhase::ApplyLive
                    : loops ? ConfigWritePhase::ConfigureLoops : ConfigWritePhase::StageModules;
                ConfigWrite write{address, id, param.bits, ConfigWriteDomain::Pending, phase, {}};
                if (param.binding) { write.value = resolvedBinding(nodes, *param.binding); }
                if (!pending)
                {
                    if (configured->instance.state != 0) { write.domain = ConfigWriteDomain::Offline; }
                    else if (loops) { write.domain = ConfigWriteDomain::System; }
                    else
                    {
                        write.domain = ConfigWriteDomain::Loop;
                        write.running_loop = configured->instance.loop;
                    }
                }
                auto &ops = !pending ? live : loops ? plan.operations : pending_modules;
                ops.emplace_back(std::move(write));
            }
            if (change.action != ConfigLayoutAction::Update || !change.params.empty())
            {
                (loops ? plan.diff.loops : plan.diff.instances).push_back(std::move(change));
            }
        }
    }
    const auto append = [&](auto &ops) {
        plan.operations.insert(plan.operations.end(), std::make_move_iterator(ops.begin()), std::make_move_iterator(ops.end()));
    };
    append(pending_modules);
    append(pending_system);
    plan.reboot_required = !plan.operations.empty();
    append(live);
    if (config.name && *config.name != snapshot.info.name)
    {
        plan.diff.name = std::pair{snapshot.info.name, *config.name};
        plan.operations.emplace_back(ConfigSetName{*config.name});
    }
}
} // namespace

ConfigIssues detail::validateConfigInput(const DeviceSnapshot &snapshot, const DeviceConfig &config,
                                         const ConfigOptions &options)
{
    ConfigIssues issues;
    checkInputHeader(snapshot, config, options, issues);
    if (config.system && !config.system->empty())
    {
        if (const auto *type = findType(snapshot, defs::system::kTypeId))
        {
            checkInputParams(*type, *config.system, "system.", issues);
        }
        else { issues.push_back({"system", "device has no system descriptor"}); }
    }
    if (config.loops)
    {
        const auto *type = findType(snapshot, defs::loop::kTypeId);
        for (const auto &[label, loop] : *config.loops)
        {
            const auto path = entryPath(true, label);
            if (!validLabel(label)) { issues.push_back({path, "expected 1–16 valid non-NUL UTF-8 bytes"}); }
            if (type) { checkInputParams(*type, loop.params, path + ".", issues); }
            else { issues.push_back({path, "device has no loop descriptor"}); }
        }
    }
    if (config.instances)
    {
        for (const auto &[label, instance] : *config.instances)
        {
            const auto path = entryPath(false, label);
            if (!validLabel(label)) { issues.push_back({path, "expected 1–16 valid non-NUL UTF-8 bytes"}); }
            if (config.loops && config.loops->contains(label))
            {
                issues.push_back({path, "label is already declared for a loop"});
            }
            if (!validLabel(instance.loop))
            {
                issues.push_back({path + ".loop", "expected a loop label"});
            }
            else if (!options.patch && config.loops && !config.loops->contains(instance.loop))
            {
                issues.push_back({path + ".loop", "expected a loop declared in loops"});
            }
            const auto *type = moduleType(snapshot, instance.type);
            if (type) { checkInputParams(*type, instance.params, path + ".params.", issues); }
            else { issues.push_back({path + ".type", "expected a discovered module type"}); }
        }
    }
    return issues;
}

std::expected<DeviceConfig, ConfigIssues> exportConfig(const DeviceSnapshot &snapshot,
                                                       const ConfigExportOptions &options)
{
    const auto &layout = options.pending ? snapshot.pending : snapshot.configured;
    ConfigIssues issues;
    const auto labels = indexLabels(layout, issues);
    TypesByLabel types;
    DeviceConfig result;
    result.version = 1;
    result.name = snapshot.info.name;
    if (options.include_device_id) { result.id = hex(snapshot.info.device_id); }
    auto &system = result.system.emplace();
    auto &loops = result.loops.emplace();
    auto &instances = result.instances.emplace();
    for (const auto &[label, entry] : labels)
    {
        const auto *type = findType(snapshot, entry->instance.type);
        if (type) { types.emplace(label, type); }
        else { issues.push_back({entryPath(entry->instance.type == defs::loop::kTypeId, label), "missing device type descriptor"}); }
    }

    const auto emit = [&](const ModelType &type, const ModelInstance *entry, const std::string &prefix,
                          ConfigParams &params) {
        for (const auto &[id, item] : type.items)
        {
            const auto &desc = item.descriptor;
            if (!writable(desc) || (!entry && desc.name.starts_with("link."))) { continue; }
            const auto bits = entry ? rawParam(entry->params, id) : systemParam(snapshot, desc, options.pending);
            const auto path = prefix + desc.name;
            if (!bits)
            {
                issues.push_back({path, "snapshot is missing the parameter value"});
                continue;
            }
            const bool required = linked(desc) || noneable(desc) ||
                (type.descriptor.type == defs::loop::kTypeId && (id == defs::loop::kRateHz || id == defs::loop::kRealtime));
            if (!options.all_params && !required && *bits == desc.default_bits) { continue; }
            auto value = readScalar(snapshot, layout, item, *bits);
            if (!value)
            {
                issues.push_back({path, "stored value cannot be represented in this layout view"});
                continue;
            }
            if (desc.isSource() && *bits != 0)
            {
                const auto matches = sourceMatches(types, std::get<std::string>(*value));
                if (matches.size() > 1)
                {
                    issues.push_back({path, ambiguousSource(matches)});
                    continue;
                }
            }
            params.emplace(desc.name, ConfigValue{std::move(*value), path});
        }
    };
    if (const auto *type = findType(snapshot, defs::system::kTypeId))
    {
        emit(*type, nullptr, "system.", system);
    }
    for (const auto &[label, entry] : labels)
    {
        const bool loop = entry->instance.type == defs::loop::kTypeId;
        const auto path = entryPath(loop, label);
        if (!validLabel(label))
        {
            issues.push_back({path, "expected 1–16 valid non-NUL UTF-8 bytes"});
            continue;
        }
        const auto type = types.find(label);
        if (type == types.end()) { continue; }
        if (loop)
        {
            emit(*type->second, entry, path + ".", loops[label].params);
        }
        else
        {
            const auto owner = previousLoop(layout, *entry);
            if (owner.empty())
            {
                issues.push_back({path + ".loop", "no owning loop in this layout view"});
                continue;
            }
            auto &instance = instances[label];
            instance.type = type->second->descriptor.name;
            instance.loop = owner;
            emit(*type->second, entry, path + ".params.", instance.params);
        }
    }
    if (!issues.empty()) { return std::unexpected(std::move(issues)); }
    return result;
}

std::expected<ConfigPlan, ConfigIssues> planConfig(const DeviceSnapshot &snapshot, const DeviceConfig &config,
                                                  const ConfigOptions &options)
{
    Planner planner(snapshot, config, options);
    planner.buildLayout();
    if (const auto *type = findType(snapshot, defs::system::kTypeId))
    {
        planner.fillParams(*type, config.system ? &*config.system : nullptr, nullptr, planner.system);
    }
    else if (config.system && !config.system->empty())
    {
        planner.issues.push_back({"system", "device has no system descriptor"});
    }
    for (auto &[label, node] : planner.nodes)
    {
        planner.fillParams(node.type, node.declared, &node, node.params);
    }
    planner.checkLayout();
    if (planner.issues.empty()) { planner.makeOperations(); }
    if (!planner.issues.empty()) { return std::unexpected(std::move(planner.issues)); }
    return std::move(planner.plan);
}

ConfigIssues validateConfig(const DeviceSnapshot &snapshot, const DeviceConfig &config, const ConfigOptions &options)
{
    auto validation_options = options;
    validation_options.force_device = true;
    auto result = planConfig(snapshot, config, validation_options);
    return result ? ConfigIssues{} : std::move(result.error());
}
} // namespace drivelink
