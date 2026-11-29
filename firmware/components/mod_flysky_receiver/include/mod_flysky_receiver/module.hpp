#pragma once

#include "core/module_type.hpp"
#include "core_os/types.hpp"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>

namespace mod_flysky_receiver {

struct ReadResult {
    size_t size = 0;
    bool lost = false;
};

class ByteSource {
public:
    virtual ~ByteSource() = default;

    /// One nonblocking read into the caller's buffer. Lost means continuity
    /// was broken and any bytes from this call must be ignored. During
    /// recovery return an empty read until new bytes can be trusted.
    virtual ReadResult read(std::span<uint8_t> bytes) = 0;
};

/// Platform factory. Setup-only, with a single caller holding the receiver
/// claim. On failure it releases any resources acquired during setup.
std::unique_ptr<ByteSource> openByteSource(uint8_t port, uint8_t rx_pin, core_os::Err &err);

extern const core::ModuleType kType;

} // namespace mod_flysky_receiver
