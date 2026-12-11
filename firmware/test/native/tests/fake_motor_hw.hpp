#pragma once

// A fake driver backend for mod_motor/hardware.hpp. The native tests link it
// in place of module_adapters_idf/src/motor_hw_idf.cpp. Fixed storage, atomics only: the
// modules call write/forceLow/releaseForce/read inside real-time ticks and
// from a monitor thread, so nothing here may allocate or block.

#include "core_os/types.hpp"
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>

namespace fake_motor_hw {

struct Output {
    uint8_t unit = 0, pwm_pin = 0, dir_pin = 0;
    uint32_t pwm_freq_hz = 0;
    std::atomic<bool> open{false};
    std::atomic<bool> forced{false};
    std::atomic<float> duty{0};          // last successful write
    std::atomic<uint32_t> writes{0}, forces{0}, releases{0};
    std::atomic<uint32_t> polls{0};      // poll() calls
    std::atomic<uint32_t> writes_at_poll{0}; // `writes` when poll() last ran
    std::atomic<bool> fail_write{false}, fail_force{false}, fail_release{false};
    /// One-shot: called inside releaseForce() before the release lands, to
    /// place a concurrent monitor stop exactly in the race window.
    void (*during_release)(void *) = nullptr;
    void *during_release_ctx = nullptr;
    /// The duty the pins drive now: zero while forced.
    float effective() const { return forced.load() ? 0.F : duty.load(); }
};

struct Counter {
    uint8_t unit = 0, pin_a = 0, pin_b = 0;
    bool pullup = false;
    uint16_t glitch_ns = 0;
    std::atomic<bool> open{false};
    std::atomic<int32_t> count{0};
    std::atomic<bool> fail_read{false};
    /// Measured timing (an aux-like counter): reads report `time_us`. Set
    /// `next_measured` before the open. Either timing: no new sample while
    /// `stale`.
    bool measured = false;
    std::atomic<int64_t> time_us{0};
    std::atomic<bool> stale{false};
    /// One-shot: the next fresh read reports `restart`.
    std::atomic<bool> restart{false};
    std::atomic<uint32_t> polls{0}, reads{0};
    std::atomic<uint32_t> reads_at_poll{0}; // `reads` when poll() last ran
};

inline constexpr size_t kMax = 8;
/// The S3's units: an open takes the unit it names, refused while another
/// open output or counter holds it (kErrBusy) or past these (kErrInvalidArg).
inline constexpr uint8_t kPwmUnits = 6, kCounterUnits = 4;
inline constexpr core_os::Err kErrInvalidArg = 0x102; // ESP_ERR_INVALID_ARG
inline constexpr core_os::Err kErrBusy = 0x103;       // ESP_ERR_INVALID_STATE
/// In open order. A failed open takes no slot.
extern std::array<Output, kMax> outputs;
extern std::array<Counter, kMax> counters;
extern size_t output_count, counter_count;
/// The error the next openPwmDir / openQuadrature returns (0: succeed).
extern core_os::Err fail_next_pwm_open, fail_next_quadrature_open;
/// The next openQuadrature gives a counter with measured timing (one-shot).
extern bool next_measured;

/// Forget every output and counter. Call with no module alive.
void reset();

} // namespace fake_motor_hw
