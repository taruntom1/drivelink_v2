#pragma once

#include <array>
#include <optional>
#include <vector>

#include "bus_master/i2c_clear.hpp"
#include "core_os/types.hpp"

namespace fake_bus_master {

inline constexpr core_os::Err kAborted = 1;
inline constexpr core_os::Err kTimeout = 2;
inline constexpr core_os::Err kDriverError = 3;
inline constexpr std::array<uint8_t, 4> kSpiReply{4, 3, 2, 1};
inline constexpr uint8_t kI2cReplyByte = 0x42;
inline constexpr int64_t kI2cCallUs = 1'000;

struct SpiState {
    uint8_t unit = 0xFF; ///< the unit the last open named
    bool pending = false;
    bool ready = false;
    std::optional<int64_t> edge_us;
    unsigned polls = 0;
    unsigned close_errors = 0;
    bool closed_pending = false;
};

enum class I2cOperation { Open, Close, Add, Remove, Clear };

struct I2cCall {
    I2cOperation operation;
    uint8_t address = 0;
    bool operator==(const I2cCall &) const = default;
};

struct I2cState {
    std::vector<I2cCall> calls;
    core_os::Err transfer_error = core_os::kOk;
    uint8_t low_lines = 0;
    uint8_t low_after_transfer = 0;
    bus_master::I2cClearResult clear_result{};
};

extern SpiState spi;
extern I2cState i2c;

} // namespace fake_bus_master
