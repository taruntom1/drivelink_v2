#pragma once

// vdev's plant for the simulated auxes of bus.sim (README.md, "Aux
// controllers"): on each simulated aux, the k-th encoder channel follows the
// k-th motor channel through a first-order motor. It runs on its own thread
// and only uses bus.sim's simChannel()/setSimEncoder(), which any thread but
// a loop's tick may call.

#include <atomic>
#include <thread>

namespace vdev {

class AuxPlant {
public:
    /// The motor's speed at full duty, in counts per second (2 rev/s at
    /// 1440 counts/rev), and its time constant.
    static constexpr double kFullSpeedCountsPerS = 2880.0;
    static constexpr double kTauS = 0.1;

    AuxPlant();
    ~AuxPlant();
    AuxPlant(const AuxPlant &) = delete;
    AuxPlant &operator=(const AuxPlant &) = delete;

private:
    void run();

    std::atomic<bool> m_stop{false};
    std::thread m_thread;
};

} // namespace vdev
