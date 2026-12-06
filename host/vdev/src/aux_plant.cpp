// vdev's plant for bus.sim's simulated auxes (aux_plant.hpp).

#include "aux_plant.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>

#include "bus_sim.hpp"
#include "drivelink/protocol/aux_link/channels.hpp"

namespace vdev {
namespace {

constexpr size_t kChannels = 16;
using drivelink::protocol::aux_link::ChannelClass;
/// bus.sim's node ids: 0..15 with SPI framing, 0x08..0x17 with I2C.
constexpr std::array<uint8_t, 2> kFirstNode{0x00, 0x08};
constexpr uint8_t kNodesPerFraming = 16;

/// One encoder channel's motor.
struct Wheel {
    double velocity = 0; ///< counts per second
    double position = 0; ///< counts
    int32_t written = 0; ///< the count the plant set last
    bool known = false;
};

} // namespace

AuxPlant::AuxPlant() : m_thread([this] { run(); }) {}

AuxPlant::~AuxPlant()
{
    m_stop.store(true);
    m_thread.join();
}

void AuxPlant::run()
{
    // Indexed by framing, node and channel: fixed storage.
    static std::array<std::array<std::array<Wheel, kChannels>, kNodesPerFraming>, 2> wheels{};
    auto last = std::chrono::steady_clock::now();
    while (!m_stop.load()) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        const auto now = std::chrono::steady_clock::now();
        const double dt = std::chrono::duration<double>(now - last).count();
        last = now;
        for (size_t framing = 0; framing < kFirstNode.size(); ++framing) {
            for (uint8_t n = 0; n < kNodesPerFraming; ++n) {
                const auto node = static_cast<uint8_t>(kFirstNode[framing] + n);
                std::array<mod_bus::sim::SimChannelState, kChannels> ch{};
                if (!mod_bus::sim::simChannel(node, 0, ch[0])) {
                    continue; // no such aux (absent, or no bus.sim running)
                }
                for (uint8_t c = 1; c < kChannels; ++c) {
                    (void)mod_bus::sim::simChannel(node, c, ch[c]);
                }
                // The k-th encoder follows the k-th motor, by channel class:
                // a closed encoder still takes its motor, so the pairing
                // does not shift when one fails to open.
                size_t motor = 0;
                for (uint8_t c = 0; c < kChannels; ++c) {
                    const auto cls = static_cast<ChannelClass>(ch[c].cls);
                    if (cls != ChannelClass::Encoder && cls != ChannelClass::ClosedLoop) {
                        continue;
                    }
                    size_t paired = c;
                    if (cls == ChannelClass::Encoder) {
                        while (motor < kChannels && ch[motor].cls != static_cast<uint8_t>(ChannelClass::Motor)) {
                            ++motor;
                        }
                        paired = motor;
                        if (motor < kChannels) {
                            ++motor;
                        }
                    }
                    if (!ch[c].open) {
                        continue;
                    }
                    double duty = 0;
                    if (paired < kChannels && ch[paired].open) {
                        duty = static_cast<double>(ch[paired].motor_magnitude) / 32767.0;
                        duty = ch[paired].motor_reverse ? -duty : duty;
                    }
                    Wheel &w = wheels[framing][n][c];
                    if (!w.known || ch[c].encoder_count != w.written) {
                        // A fresh aux (its count restarted) or someone else
                        // set the count: follow it, from rest.
                        w.position = ch[c].encoder_count;
                        w.velocity = 0;
                        w.known = true;
                    }
                    w.velocity += (duty * kFullSpeedCountsPerS - w.velocity) * std::min(dt / kTauS, 1.0);
                    w.position += w.velocity * dt;
                    w.written = static_cast<int32_t>(std::lround(w.position));
                    (void)mod_bus::sim::setSimEncoder(node, c, w.written);
                }
            }
        }
    }
}

} // namespace vdev
