#pragma once

#include <ryml.hpp>
#include <charconv>
#include <cmath>
#include <string>
#include <string_view>
#include <type_traits>

namespace drivelink::config_yaml
{
// Quoted flow mappings and sequences form JSON when every scalar is a JSON
// literal. This also preserves keys like 'NaN' that ryml's JSON emitter
// normalizes before quoting.
class EmitTree
{
public:
    explicit EmitTree(bool json) : json_(json) {}

    ryml::NodeRef root() { return tree_.rootref(); }

    void map(ryml::NodeRef node) const { node.set_map(json_ ? ryml::FLOW_SL : ryml::BLOCK); }
    void sequence(ryml::NodeRef node) const { node.set_seq(json_ ? ryml::FLOW_SL : ryml::BLOCK); }
    ryml::NodeRef element(ryml::NodeRef parent) const { return parent.append_child(); }

    ryml::NodeRef member(ryml::NodeRef parent, std::string_view name) const
    {
        auto child = parent.append_child();
        child.set_key(copy(name), plain(name) ? ryml::KEY_PLAIN : ryml::KEY_DQUO);
        return child;
    }

    void string(ryml::NodeRef node, std::string_view value) const
    {
        node.set_val(copy(value), plain(value) ? ryml::VAL_PLAIN : ryml::VAL_DQUO);
    }

    void literal(ryml::NodeRef node, std::string_view value) const
    {
        node.set_val(copy(value), ryml::VAL_PLAIN);
    }

    // The caller supplies a finite number. Explicitly preserve the float
    // syntax for a whole-valued double, including negative zero.
    template<class Number>
    void number(ryml::NodeRef node, Number value) const
    {
        char buffer[64];
        const auto result = std::to_chars(buffer, buffer + sizeof(buffer), value);
        std::string_view text(buffer, result.ptr);
        if constexpr (std::is_floating_point_v<Number>)
        {
            if (text.find_first_of(".eE") == std::string_view::npos)
            {
                literal(node, std::string(text) + ".0");
                return;
            }
        }
        literal(node, text);
    }

    std::string emit() const
    {
        auto raw = ryml::emitrs_yaml<std::string>(tree_);
        std::string escaped;
        escaped.reserve(raw.size());
        constexpr std::string_view hex = "0123456789abcdef";
        for (size_t i = 0; i < raw.size(); ++i)
        {
            auto byte = static_cast<unsigned char>(raw[i]);
            const auto next = i + 1 < raw.size() ? static_cast<unsigned char>(raw[i + 1]) : 0;
            if (byte == 0xC2 && next >= 0x80 && next <= 0x9F)
            {
                byte = static_cast<unsigned char>(next);
                ++i;
            }
            else if ((byte >= 0x20 && byte != 0x7F) || byte == '\n')
            {
                escaped += raw[i];
                continue;
            }
            // ryml quotes these strings but can leave raw control bytes in
            // the quoted text. Use an escape valid in both YAML and JSON.
            escaped += "\\u00";
            escaped += hex[byte >> 4];
            escaped += hex[byte & 15];
        }
        return escaped;
    }

private:
    mutable ryml::Tree tree_;
    bool json_;

    ryml::csubstr copy(std::string_view text) const
    {
        if (text.empty()) { return ""; }
        return tree_.copy_to_arena({text.data(), text.size()});
    }

    bool plain(std::string_view text) const
    {
        constexpr std::string_view letters = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ_";
        constexpr std::string_view safe = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ_0123456789.-";
        return !json_ && !text.empty() && letters.find(text.front()) != std::string_view::npos &&
               text.find_first_not_of(safe) == std::string_view::npos &&
               text != "null" && text != "Null" && text != "NULL" &&
               text != "true" && text != "True" && text != "TRUE" &&
               text != "false" && text != "False" && text != "FALSE";
    }
};
} // namespace drivelink::config_yaml
