#pragma once

#include "drivelink/protocol/sha256.hpp"
#include "drivelink/protocol/wire_codec.hpp"
#include <algorithm>

namespace drivelink::protocol {

inline constexpr std::array<uint8_t, 8> kAppMagic{'D', 'L', 'A', 'P', 'P', 0, '\r', '\n'};
inline constexpr uint8_t kAppDescriptorVersion = 1;
inline constexpr size_t kAppDescriptorScanBytes = 4096;
inline constexpr size_t kAppDescriptorBytes = 88;

struct AppDescriptor {
    uint8_t mcu_kind = 0;
    uint16_t board_id = 0;
    uint32_t hwcaps_hash = 0;
    std::array<char, 33> version{};
    std::array<uint8_t, 8> build_id{};
    Sha256Digest elf_sha256{};
};

inline bool readAppDescriptor(std::span<const uint8_t> bytes, AppDescriptor &out)
{
    if (bytes.size() != kAppDescriptorBytes || !std::ranges::equal(bytes.first(kAppMagic.size()), kAppMagic)) {
        return false;
    }
    wire::Reader reader(bytes.data() + kAppMagic.size(), bytes.size() - kAppMagic.size());
    if (reader.readU8() != kAppDescriptorVersion) { return false; }
    AppDescriptor desc;
    desc.mcu_kind = reader.readU8();
    desc.board_id = reader.readU16Le();
    desc.hwcaps_hash = reader.readU32Le();
    for (size_t i = 0; i < desc.version.size() - 1; ++i) { desc.version[i] = static_cast<char>(reader.readU8()); }
    for (auto &byte : desc.build_id) { byte = reader.readU8(); }
    for (auto &byte : desc.elf_sha256) { byte = reader.readU8(); }
    if (!reader.done() || !desc.mcu_kind || !desc.board_id || !desc.version[0] || desc.version[31] ||
        desc.elf_sha256 == Sha256Digest{} || !std::ranges::equal(desc.build_id, std::span(desc.elf_sha256).first<8>())) {
        return false;
    }
    out = desc;
    return true;
}

inline bool findAppDescriptor(std::span<const uint8_t> image, AppDescriptor &out)
{
    const auto prefix = image.first(std::min(image.size(), kAppDescriptorScanBytes));
    const auto first = std::ranges::search(prefix, kAppMagic);
    if (first.empty() || !std::ranges::search(std::ranges::subrange(first.begin() + 1, prefix.end()), kAppMagic).empty()) {
        return false;
    }
    const auto offset = static_cast<size_t>(first.begin() - prefix.begin());
    return prefix.size() - offset >= kAppDescriptorBytes && readAppDescriptor(prefix.subspan(offset, kAppDescriptorBytes), out);
}

/// Streaming equivalent of `findAppDescriptor()` over sequential WRITE chunks
/// in the first `kAppDescriptorScanBytes` bytes, avoiding a 4 KiB scratch buffer.
class AppDescriptorScanner {
public:
    void reset() noexcept
    {
        m_pos = 0;
        m_match = 0;
        m_magic_count = 0;
        m_desc_len = 0;
        m_desc_buf.fill(0);
    }

    void update(std::span<const uint8_t> bytes) noexcept
    {
        static_assert([]() constexpr {
            for (size_t i = 1; i < kAppMagic.size(); ++i) {
                if (kAppMagic[i] == kAppMagic[0]) { return false; }
            }
            return true;
        }());
        if (m_pos >= kAppDescriptorScanBytes || bytes.empty()) { return; }
        const size_t n = std::min(bytes.size(), kAppDescriptorScanBytes - m_pos);
        for (const uint8_t b : bytes.first(n)) {
            ++m_pos;
            if (m_magic_count == 1U && m_desc_len < kAppDescriptorBytes) {
                m_desc_buf[m_desc_len++] = b;
            }
            if (b == kAppMagic[m_match]) {
                if (++m_match == kAppMagic.size()) {
                    m_match = 0;
                    if (m_magic_count < 2U) { ++m_magic_count; }
                    if (m_magic_count == 1U) {
                        std::ranges::copy(kAppMagic, m_desc_buf.begin());
                        m_desc_len = static_cast<uint8_t>(kAppMagic.size());
                    }
                }
            } else {
                m_match = (b == kAppMagic[0]) ? 1U : 0U;
            }
        }
    }

    bool finish(AppDescriptor &out) const noexcept
    {
        return m_magic_count == 1U && m_desc_len == kAppDescriptorBytes && readAppDescriptor(m_desc_buf, out);
    }

private:
    uint16_t m_pos = 0;
    uint8_t m_match = 0;
    uint8_t m_magic_count = 0;
    uint8_t m_desc_len = 0;
    std::array<uint8_t, kAppDescriptorBytes> m_desc_buf{};
};

} // namespace drivelink::protocol
