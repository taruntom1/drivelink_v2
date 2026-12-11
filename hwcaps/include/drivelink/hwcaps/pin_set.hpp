#pragma once

#include <array>
#include <cstdint>

#include "drivelink/hwcaps/types.hpp"

namespace drivelink::hwcaps {

/// A set of pin codes (0..254; `kNoPin`, 0xFF, is never a member). Fixed
/// size, no allocation: the checker's extra reserved pins and the core's
/// closed pins.
class PinSet {
public:
    constexpr void insert(uint8_t code) noexcept
    {
        if (code != kNoPin) {
            m_words[code >> 6U] |= uint64_t{1} << (code & 63U);
        }
    }

    constexpr bool contains(uint8_t code) const noexcept
    {
        return code != kNoPin && (m_words[code >> 6U] & (uint64_t{1} << (code & 63U))) != 0U;
    }

    constexpr PinSet &operator|=(const PinSet &o) noexcept
    {
        for (size_t i = 0; i < m_words.size(); ++i) {
            m_words[i] |= o.m_words[i];
        }
        return *this;
    }

    constexpr void clear() noexcept { m_words = {}; }

    constexpr bool operator==(const PinSet &) const = default;

private:
    std::array<uint64_t, 4> m_words{};
};

} // namespace drivelink::hwcaps
