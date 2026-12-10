#include "drivelink/config_yaml.hpp"
#include <ryml.hpp>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <limits>
#include <set>

namespace drivelink
{
namespace
{
using Node = ryml::ConstNodeRef;

std::string_view view(ryml::csubstr text)
{
    return text.str ? std::string_view(text.str, text.len) : std::string_view{};
}

[[noreturn]] void fail(std::string path, std::string message, ryml::Location location = {})
{
    if (location.line != ryml::npos && location.col != ryml::npos)
    {
        message = "line " + std::to_string(location.line + 1) + ", column " +
                  std::to_string(location.col + 1) + ": " + message;
    }
    throw ConfigValidationIssue{std::move(path), std::move(message)};
}

ryml::Callbacks parseCallbacks()
{
    ryml::Callbacks callbacks;
    callbacks.set_error_parse([](ryml::csubstr message, const ryml::ErrorDataParse &error, void *) {
        fail("$", std::string(view(message)), error.ymlloc);
    });
    callbacks.set_error_basic([](ryml::csubstr message, const ryml::ErrorDataBasic &, void *) {
        fail("$", std::string(view(message)));
    });
    callbacks.set_error_visit([](ryml::csubstr message, const ryml::ErrorDataVisit &, void *) {
        fail("$", std::string(view(message)));
    });
    return callbacks;
}

std::string childPath(std::string_view parent, std::string_view key)
{
    return parent == "$" ? std::string(key) : std::string(parent) + '.' + std::string(key);
}

enum class Tag { Implicit, String, Null, Bool, Int, Float, Map, Seq, Unsupported };

Tag readTag(std::string_view tag)
{
    if (tag.empty()) { return Tag::Implicit; }
    if (tag == "!") { return Tag::String; }
    if (tag.starts_with("!<")) { tag.remove_prefix(1); }
    if (tag.starts_with('<') && tag.ends_with('>')) { tag = tag.substr(1, tag.size() - 2); }
    if (tag.starts_with("!!")) { tag.remove_prefix(2); }
    else if (tag.starts_with("tag:yaml.org,2002:")) { tag.remove_prefix(18); }
    else { return Tag::Unsupported; }
    if (tag == "str") { return Tag::String; }
    if (tag == "null") { return Tag::Null; }
    if (tag == "bool") { return Tag::Bool; }
    if (tag == "int") { return Tag::Int; }
    if (tag == "float") { return Tag::Float; }
    if (tag == "map") { return Tag::Map; }
    if (tag == "seq") { return Tag::Seq; }
    return Tag::Unsupported;
}

std::string_view withoutSign(std::string_view text)
{
    if (text.starts_with('+') || text.starts_with('-')) { text.remove_prefix(1); }
    return text;
}

bool digits(std::string_view text, std::string_view alphabet)
{
    return !text.empty() && text.find_first_not_of(alphabet) == std::string_view::npos;
}

constexpr std::string_view decimal = "0123456789";

int integerBase(std::string_view text)
{
    if (digits(withoutSign(text), decimal)) { return 10; }
    if (text.starts_with("0x") && digits(text.substr(2), "0123456789abcdefABCDEF")) { return 16; }
    if (text.starts_with("0o") && digits(text.substr(2), "01234567")) { return 8; }
    return 0;
}

bool decimalNumber(std::string_view text)
{
    text = withoutSign(text);
    const auto exponent = text.find_first_of("eE");
    if (exponent != std::string_view::npos)
    {
        if (!digits(withoutSign(text.substr(exponent + 1)), decimal)) { return false; }
        text = text.substr(0, exponent);
    }
    const auto dot = text.find('.');
    if (dot == std::string_view::npos) { return digits(text, decimal); }
    const auto whole = text.substr(0, dot);
    const auto fraction = text.substr(dot + 1);
    return !(whole.empty() && fraction.empty()) && (whole.empty() || digits(whole, decimal)) &&
           (fraction.empty() || digits(fraction, decimal));
}

bool nonfinite(std::string_view text)
{
    const auto unsigned_text = withoutSign(text);
    return unsigned_text == ".inf" || unsigned_text == ".Inf" || unsigned_text == ".INF" ||
           text == ".nan" || text == ".NaN" || text == ".NAN";
}

Tag implicitTag(std::string_view text)
{
    if (text.empty() || text == "~" || text == "null" || text == "Null" || text == "NULL") { return Tag::Null; }
    if (text == "true" || text == "True" || text == "TRUE" ||
        text == "false" || text == "False" || text == "FALSE") { return Tag::Bool; }
    if (integerBase(text)) { return Tag::Int; }
    if (decimalNumber(text) || nonfinite(text)) { return Tag::Float; }
    return Tag::String;
}

std::optional<ConfigScalar> integer(std::string_view text)
{
    const int base = integerBase(text);
    if (!base) { return std::nullopt; }
    const bool negative = text.starts_with('-');
    text = base == 10 ? withoutSign(text) : text.substr(2);
    uint64_t magnitude = 0;
    const auto result = std::from_chars(text.data(), text.data() + text.size(), magnitude, base);
    if (result.ec != std::errc{}) { return std::nullopt; }
    if (!negative) { return ConfigScalar{magnitude}; }
    constexpr uint64_t min_magnitude = uint64_t{std::numeric_limits<int64_t>::max()} + 1;
    if (magnitude > min_magnitude) { return std::nullopt; }
    const auto value = magnitude == min_magnitude ? std::numeric_limits<int64_t>::min() : -static_cast<int64_t>(magnitude);
    return ConfigScalar{value};
}

std::optional<double> floating(std::string_view text)
{
    if (!decimalNumber(text)) { return std::nullopt; }
    if (text.starts_with('+')) { text.remove_prefix(1); }
    double value = 0;
    const auto result = std::from_chars(text.data(), text.data() + text.size(), value);
    if (result.ec != std::errc{} || result.ptr != text.data() + text.size() || !std::isfinite(value))
    {
        return std::nullopt;
    }
    return value;
}

uint32_t surrogate(std::string_view text, size_t offset)
{
    if (text.size() - offset < 3 || static_cast<unsigned char>(text[offset]) != 0xED) { return 0; }
    const auto second = static_cast<unsigned char>(text[offset + 1]);
    const auto third = static_cast<unsigned char>(text[offset + 2]);
    if (second < 0xA0 || second > 0xBF || (third & 0xC0) != 0x80) { return 0; }
    return 0xD000u | (uint32_t{second & 0x3Fu} << 6) | (third & 0x3Fu);
}

struct Slot
{
    Node node;
    bool key = false;

    bool isRef() const { return key ? node.is_key_ref() : node.is_val_ref(); }
    bool isContainer() const { return !key && node.is_container(); }
    bool isQuoted() const { return key ? node.is_key_quoted() : node.is_val_quoted(); }
    std::string_view text() const { return view(key ? node.key() : node.val()); }
    std::string_view tag() const
    {
        if (key) { return node.has_key_tag() ? view(node.key_tag()) : std::string_view{}; }
        return node.has_val_tag() ? view(node.val_tag()) : std::string_view{};
    }
};

class ConfigReader
{
public:
    ConfigReader(std::string_view text)
    {
        ryml::parse_in_arena(&parser_, {text.data(), text.size()}, &tree_);
    }

    DeviceConfig read()
    {
        Node root = std::as_const(tree_).rootref();
        if (root.is_stream())
        {
            if (root.num_children() != 1) { error(root, "$", "expected one YAML document"); }
            root = root.first_child();
        }
        index(root, 0);
        if (!aliases_.empty()) { checkExpansion({root}, 0); }

        DeviceConfig config;
        forMap(root, "$", [&](const std::string &key, Node child, const std::string &path) {
            if (key == "version") { config.version = version(child, path); }
            else if (key == "device") { readDevice(config, child, path); }
            else if (key == "system") { flatten(child, path, "", config.system.emplace()); }
            else if (key == "loops")
            {
                auto &loops = config.loops.emplace();
                forMap(child, path, [&](const std::string &label, Node loop, const std::string &loop_path) {
                    flatten(loop, loop_path, "", loops[label].params);
                });
            }
            else if (key == "instances")
            {
                auto &instances = config.instances.emplace();
                forMap(child, path, [&](const std::string &label, Node entry, const std::string &entry_path) {
                    instances.emplace(label, readInstance(entry, entry_path));
                });
            }
            else { error(child, path, "unknown top-level key"); }
        });
        if (!config.version) { error(root, "version", "required key is missing"); }
        return config;
    }

private:
    // Count both visits and bytes before expanding a document with aliases.
    // A bound on nesting also keeps the file walker itself off deep recursion.
    static constexpr size_t max_depth = 64;
    static constexpr size_t max_expanded_slots = 65536;
    static constexpr size_t max_expanded_bytes = 8 * 1024 * 1024;

    ryml::Tree tree_{parseCallbacks()};
    ryml::EventHandlerTree handler_{&tree_, tree_.root_id()};
    ryml::Parser parser_{&handler_, ryml::ParserOptions{}.locations(true).resolve_tags(true).resolve_tags_all(true)};
    std::map<std::string_view, Slot> anchors_;
    std::map<std::pair<ryml::id_type, bool>, Slot> aliases_;
    std::set<ryml::id_type> active_;
    size_t expanded_slots_ = 0;
    size_t expanded_bytes_ = 0;

    [[noreturn]] void error(Node node, std::string path, std::string message) const
    {
        fail(std::move(path), std::move(message), node.location(parser_));
    }

    void indexSlot(Slot slot)
    {
        const Node node = slot.node;
        if (slot.isRef())
        {
            const auto ref = view(slot.key ? node.key_ref() : node.val_ref());
            const auto found = anchors_.find(ref);
            if (found == anchors_.end()) { error(node, "$", "unresolved alias *" + std::string(ref)); }
            aliases_.emplace(std::pair{node.id(), slot.key}, found->second);
        }
        else if (slot.key ? node.has_key_anchor() : node.has_val_anchor())
        {
            const auto anchor = view(slot.key ? node.key_anchor() : node.val_anchor());
            anchors_.insert_or_assign(anchor, slot);
        }
    }

    void index(Node node, size_t depth)
    {
        if (depth > max_depth) { error(node, "$", "configuration nesting limit exceeded"); }
        if (node.has_key()) { indexSlot({node, true}); }
        indexSlot({node});
        for (Node child : node.children()) { index(child, depth + 1); }
    }

    Slot resolved(Slot slot) const
    {
        return slot.isRef() ? aliases_.at({slot.node.id(), slot.key}) : slot;
    }

    void checkExpansion(Slot use, size_t depth)
    {
        const auto slot = resolved(use);
        if (depth > max_depth || ++expanded_slots_ > max_expanded_slots)
        {
            error(use.node, "$", "YAML alias expansion limit exceeded");
        }
        if (slot.isContainer())
        {
            if (!active_.insert(slot.node.id()).second) { error(use.node, "$", "cyclic YAML alias"); }
            for (Node child : slot.node.children())
            {
                if (child.has_key()) { checkExpansion({child, true}, depth + 1); }
                checkExpansion({child}, depth + 1);
            }
            active_.erase(slot.node.id());
        }
        else if (slot.key || slot.node.has_val())
        {
            const auto size = slot.text().size();
            if (size > max_expanded_bytes - expanded_bytes_)
            {
                error(use.node, "$", "YAML alias expansion byte limit exceeded");
            }
            expanded_bytes_ += size;
        }
    }

    Tag tag(Slot slot, const std::string &path) const
    {
        const auto type = readTag(slot.tag());
        if (type == Tag::Unsupported)
        {
            error(slot.node, path, "unsupported YAML tag " + std::string(slot.tag()));
        }
        return type;
    }

    ConfigScalar scalar(Slot use, const std::string &path) const
    {
        const auto slot = resolved(use);
        if (slot.isContainer() || (!slot.key && !slot.node.has_val())) { error(use.node, path, "expected a scalar"); }
        const auto text = slot.text();
        const Tag implied = implicitTag(text);
        const Tag explicit_tag = tag(slot, path);
        const Tag type = explicit_tag == Tag::Implicit ? (slot.isQuoted() ? Tag::String : implied) : explicit_tag;
        switch (type)
        {
        case Tag::String: return decodeString(text, use.node, path);
        case Tag::Null:
            if (implied == Tag::Null) { return std::monostate{}; }
            break;
        case Tag::Bool:
            if (implied == Tag::Bool) { return text == "true" || text == "True" || text == "TRUE"; }
            break;
        case Tag::Int:
            if (const auto value = integer(text)) { return *value; }
            error(use.node, path, "integer is invalid or out of range");
        case Tag::Float:
            if (const auto value = floating(text)) { return *value; }
            error(use.node, path, "expected a finite number in range");
        default: break;
        }
        error(use.node, path, "scalar does not match its YAML tag");
    }

    std::string decodeString(std::string_view text, Node use, const std::string &path) const
    {
        // The parser decodes each \u escape independently. Combine a JSON
        // surrogate pair into one UTF-8 scalar before comparing keys or labels.
        if (text.find('\xED') == std::string_view::npos) { return std::string(text); }
        std::string decoded;
        decoded.reserve(text.size());
        for (size_t i = 0; i < text.size();)
        {
            const auto high = surrogate(text, i);
            if (!high)
            {
                decoded += text[i++];
                continue;
            }
            const auto low = surrogate(text, i + 3);
            if (high > 0xDBFF || low < 0xDC00)
            {
                error(use, path, "unpaired Unicode surrogate");
            }
            const auto codepoint = 0x10000u + ((high - 0xD800u) << 10) + (low - 0xDC00u);
            uint8_t utf8[4];
            const auto bytes = c4::decode_code_point(utf8, sizeof(utf8), codepoint);
            decoded.append(reinterpret_cast<const char *>(utf8), bytes);
            i += 6;
        }
        return decoded;
    }

    std::string string(Slot slot, const std::string &path) const
    {
        auto value = scalar(slot, path);
        if (auto *text = std::get_if<std::string>(&value)) { return std::move(*text); }
        error(slot.node, path, "expected a string");
    }

    int64_t version(Node node, const std::string &path) const
    {
        const auto value = scalar({node}, path);
        if (const auto *signed_value = std::get_if<int64_t>(&value)) { return *signed_value; }
        if (const auto *unsigned_value = std::get_if<uint64_t>(&value);
            unsigned_value && *unsigned_value <= uint64_t{std::numeric_limits<int64_t>::max()})
        {
            return static_cast<int64_t>(*unsigned_value);
        }
        error(node, path, "expected an integer version");
    }

    template<class Read>
    void forMap(Node use, const std::string &path, Read read) const
    {
        const auto slot = resolved({use});
        const Tag type = tag(slot, path);
        if (slot.key || !slot.node.is_map() || (type != Tag::Map && type != Tag::Implicit))
        {
            error(use, path, "expected a mapping");
        }
        std::set<std::string> keys;
        for (Node child : slot.node.children())
        {
            const auto key_slot = resolved({child, true});
            const auto key = string({child, true}, path);
            const auto child_path = childPath(path, key);
            if (key == "<<" && !key_slot.isQuoted() && key_slot.tag().empty())
            {
                error(child, child_path, "YAML merge keys are unsupported");
            }
            if (!keys.insert(key).second) { error(child, child_path, "duplicate key"); }
            read(key, child, child_path);
        }
    }

    void flatten(Node node, const std::string &path, const std::string &prefix, ConfigParams &params) const
    {
        forMap(node, path, [&](const std::string &key, Node child, const std::string &child_path) {
            if (key.empty()) { error(child, child_path, "parameter key must not be empty"); }
            const auto name = prefix.empty() ? key : prefix + '.' + key;
            const auto slot = resolved({child});
            if (!slot.key && slot.node.is_map()) { flatten(child, child_path, name, params); }
            else if (!params.emplace(name, ConfigValue{scalar({child}, child_path), child_path}).second)
            {
                error(child, child_path, "duplicate flattened parameter " + name);
            }
        });
    }

    void readDevice(DeviceConfig &config, Node node, const std::string &path) const
    {
        forMap(node, path, [&](const std::string &key, Node child, const std::string &child_path) {
            if (key == "name") { config.name = string({child}, child_path); }
            else if (key == "id") { config.id = string({child}, child_path); }
            else { error(child, child_path, "unknown device key"); }
        });
    }

    InstanceConfig readInstance(Node node, const std::string &path) const
    {
        InstanceConfig instance;
        bool has_type = false, has_loop = false;
        forMap(node, path, [&](const std::string &key, Node child, const std::string &child_path) {
            if (key == "type") { instance.type = string({child}, child_path); has_type = true; }
            else if (key == "loop") { instance.loop = string({child}, child_path); has_loop = true; }
            else if (key == "params") { flatten(child, child_path, "", instance.params); }
            else { error(child, child_path, "unknown instance key"); }
        });
        if (!has_type) { error(node, childPath(path, "type"), "required key is missing"); }
        if (!has_loop) { error(node, childPath(path, "loop"), "required key is missing"); }
        return instance;
    }
};
} // namespace

std::expected<DeviceConfig, ConfigIssues> parseConfigYaml(std::string_view text)
{
    try
    {
        return ConfigReader(text).read();
    }
    catch (ConfigValidationIssue &error)
    {
        return std::unexpected(ConfigIssues{std::move(error)});
    }
}
} // namespace drivelink
