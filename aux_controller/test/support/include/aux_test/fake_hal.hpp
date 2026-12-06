#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "drivelink/aux_common/hal.hpp"

namespace aux_test {

using namespace drivelink::aux_common;

/// Records every HAL call in order, as short strings ("motorWrite 0 16384 r",
/// "enable 1"), so tests can check both values and ordering.
class FakeHal final : public Hal {
public:
    bool motorOpen(uint8_t channel, const ResolvedChannel &resolved) override;
    void motorWrite(uint8_t channel, uint16_t magnitude, bool reverse) override;
    void motorClose(uint8_t channel) override;
    bool encoderOpen(uint8_t channel, const ResolvedChannel &resolved) override;
    int32_t encoderRead(uint8_t channel) override;
    bool encoderSample(uint8_t channel, int32_t &count) override
    {
        count = encoderRead(channel);
        return !fail_sample[channel];
    }
    void encoderClose(uint8_t channel) override;
    bool servoOpen(uint8_t channel, const ResolvedChannel &resolved) override;
    void servoWrite(uint8_t channel, uint16_t pulse_us) override;
    void servoClose(uint8_t channel) override;
    void setDriverEnable(bool on) override;
    uint8_t readStraps() override { return straps; }

    /// Calls since the last take(), then forgets them.
    std::vector<std::string> take();

    std::vector<std::string> log;
    std::array<bool, 16> fail_open{};
    std::array<bool, 16> fail_encoder_open{};
    std::array<bool, 16> fail_sample{};
    std::array<int32_t, 16> counts{};
    uint8_t straps = 0;
    bool enable = false;

private:
    void record(std::string line) { log.push_back(std::move(line)); }
};

} // namespace aux_test
