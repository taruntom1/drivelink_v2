#include "flysky_source.hpp"

#include "core_os/atomics.hpp"
#include "mod_flysky_receiver/module.hpp"
#include "mod_flysky_receiver/receiver.hpp"

#include <algorithm>
#include <atomic>

namespace {

using vdev::FlyskyInput;
using mod_flysky_receiver::RawChannels;
using Frame = std::array<uint8_t, 32>;

static_assert(core_os::lockFreeAtomic<FlyskyInput>());
std::atomic<FlyskyInput> input_mode{FlyskyInput::Silent};

constexpr Frame channelFrame(const RawChannels &channels)
{
    Frame frame{32, 0x40};
    for (size_t channel = 0; channel < channels.size(); ++channel) {
        frame[2 + 2 * channel] = static_cast<uint8_t>(channels[channel]);
        frame[3 + 2 * channel] = static_cast<uint8_t>(channels[channel] >> 8);
    }
    uint16_t checksum = 0xffff;
    for (size_t i = 0; i < frame.size() - 2; ++i) {
        checksum = static_cast<uint16_t>(checksum - frame[i]);
    }
    frame[30] = static_cast<uint8_t>(checksum);
    frame[31] = static_cast<uint8_t>(checksum >> 8);
    return frame;
}

// Keep each pattern on the wire for several ticks so a reader can see both.
constexpr std::array kValidFrames{
    channelFrame({925, 1040, 1160, 1270, 1390, 1500, 1630, 1760, 1900, 2110}),
    channelFrame({1750, 2010, 1890, 1720, 1560, 1430, 1310, 1180, 1040, 890}),
};
constexpr Frame kBadFrame = [] {
    auto frame = channelFrame({1510, 1511, 1512, 1513, 1514, 1515, 1516, 1517, 1518, 1519});
    frame.back() ^= 1;
    return frame;
}();

class FlyskySource final : public mod_flysky_receiver::ByteSource {
public:
    mod_flysky_receiver::ReadResult read(std::span<uint8_t> bytes) override
    {
        const auto mode = input_mode.load(std::memory_order_relaxed);
        if (mode == FlyskyInput::Silent || bytes.size() < Frame{}.size()) {
            return {};
        }
        const auto &frame = mode == FlyskyInput::Valid ? kValidFrames[m_tick++ / 4 % kValidFrames.size()] : kBadFrame;
        std::ranges::copy(frame, bytes.begin());
        return {frame.size(), false};
    }

private:
    size_t m_tick = 0;
};

} // namespace

void vdev::setFlyskyInput(FlyskyInput input)
{
    input_mode.store(input, std::memory_order_relaxed);
}

std::unique_ptr<mod_flysky_receiver::ByteSource> mod_flysky_receiver::openByteSource(
    uint8_t, uint8_t, core_os::Err &err)
{
    err = core_os::kOk;
    return std::make_unique<FlyskySource>();
}
