#pragma once

#include <array>
#include <initializer_list>
#include <span>
#include <string_view>
#include "drivelink/protocol/wire_codec.hpp"

namespace drivelink::protocol {
inline constexpr size_t kMaxDeviceIdBytes = 16;

class DeviceId {
public:
    constexpr DeviceId() = default;
    constexpr DeviceId(std::initializer_list<uint8_t> bytes) { assign(bytes); }

    constexpr bool assign(std::span<const uint8_t> bytes)
    {
        if (bytes.size() > kMaxDeviceIdBytes) { return false; }
        std::array<uint8_t, kMaxDeviceIdBytes> next{};
        for (size_t i = 0; i < bytes.size(); ++i) { next[i] = bytes[i]; }
        m_bytes = next;
        m_size = static_cast<uint8_t>(bytes.size());
        return true;
    }

    constexpr size_t size() const { return m_size; }
    constexpr bool empty() const { return m_size == 0; }
    constexpr const uint8_t *data() const { return m_bytes.data(); }
    constexpr const uint8_t *begin() const { return data(); }
    constexpr const uint8_t *end() const { return data() + size(); }
    constexpr uint8_t &operator[](size_t i) { return m_bytes[i]; }
    constexpr const uint8_t &operator[](size_t i) const { return m_bytes[i]; }
    constexpr bool operator==(const DeviceId &) const = default;

private:
    std::array<uint8_t, kMaxDeviceIdBytes> m_bytes{};
    uint8_t m_size = 0;
};

// Zero length is reserved for an unknown ID in the agent device list.
inline bool writeDeviceId(wire::Writer &w, const DeviceId &id, bool allow_empty = false)
{
    if (id.empty() && !allow_empty) { return false; }
    w.appendU8(static_cast<uint8_t>(id.size()));
    w.appendBytes(id.data(), id.size());
    return w.ok();
}

inline bool readDeviceId(wire::Reader &r, DeviceId &out, bool allow_empty = false)
{
    const size_t size = r.readU8();
    if (!r.ok() || size > kMaxDeviceIdBytes || size > r.remaining() || (!size && !allow_empty)) { return false; }
    std::array<uint8_t, kMaxDeviceIdBytes> bytes{};
    for (size_t i = 0; i < size; ++i) { bytes[i] = r.readU8(); }
    return out.assign(std::span{bytes}.first(size));
}

// Numeric hwcaps registry values. The wire accepts unknown IDs so a newer
// board can still connect when the host has an older capability table.
struct PlatformIdentity {
    uint8_t mcu_kind = 0;
    uint8_t core_count = 0;
    uint16_t board_id = 0;
    uint32_t hwcaps_hash = 0;
    uint8_t link_transport = 0;
};

inline void writePlatformIdentity(wire::Writer &w, const PlatformIdentity &platform)
{
    w.appendU8(platform.mcu_kind);
    w.appendU8(platform.core_count);
    w.appendU16Le(platform.board_id);
    w.appendU32Le(platform.hwcaps_hash);
    w.appendU8(platform.link_transport);
}

inline PlatformIdentity readPlatformIdentity(wire::Reader &r)
{
    return {r.readU8(), r.readU8(), r.readU16Le(), r.readU32Le(), r.readU8()};
}

inline constexpr size_t kDeviceNameBytes = 16;

// UTF-8 scalar values, excluding C0/C1 controls. No normalization or truncation.
inline bool validDeviceName(std::string_view name)
{
    if (name.size() > kDeviceNameBytes) { return false; }
    for (size_t i = 0; i < name.size();) {
        const auto first = static_cast<uint8_t>(name[i++]);
        uint32_t cp = first;
        size_t extra = 0;
        uint32_t minimum = 0;
        if (first >= 0xC2 && first <= 0xDF) { cp = first & 0x1F; extra = 1; minimum = 0x80; }
        else if (first >= 0xE0 && first <= 0xEF) { cp = first & 0x0F; extra = 2; minimum = 0x800; }
        else if (first >= 0xF0 && first <= 0xF4) { cp = first & 7; extra = 3; minimum = 0x10000; }
        else if (first >= 0x80) { return false; }
        if (extra > name.size() - i) { return false; }
        for (size_t j = 0; j < extra; ++j) {
            const auto b = static_cast<uint8_t>(name[i++]);
            if ((b & 0xC0) != 0x80) { return false; }
            cp = (cp << 6) | (b & 0x3F);
        }
        if (cp < minimum || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF) ||
            cp < 0x20 || (cp >= 0x7F && cp <= 0x9F)) { return false; }
    }
    return true;
}

inline bool writeDeviceName(wire::Writer &w, std::string_view name)
{
    if (!validDeviceName(name)) { return false; }
    w.appendU8(static_cast<uint8_t>(name.size()));
    w.appendBytes(reinterpret_cast<const uint8_t *>(name.data()), name.size());
    return w.ok();
}

// Fixed output; publish only after the entire field validates. Caller checks done().
inline bool readDeviceName(wire::Reader &r, std::array<char, kDeviceNameBytes + 1> &out)
{
    const size_t n = r.readU8();
    if (!r.ok() || n > kDeviceNameBytes || n > r.remaining()) { return false; }
    std::array<char, kDeviceNameBytes + 1> next{};
    for (size_t i = 0; i < n; ++i) { next[i] = static_cast<char>(r.readU8()); }
    if (!validDeviceName({next.data(), n})) { return false; }
    out = next;
    return true;
}
} // namespace drivelink::protocol
