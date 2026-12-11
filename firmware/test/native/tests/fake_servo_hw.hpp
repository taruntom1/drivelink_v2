#pragma once

// A fake LEDC driver backend for mod_servo/hardware.hpp. The native tests link
// it in place of module_adapters_idf/src/servo_hw_idf.cpp. Models ESP32-S3's 8 LEDC channels
// and 4 frequency timers: an open takes the channel and timer it names, and
// channels naming one timer share it, reference-counted, at one frequency.
//
// Fixed storage, atomics only on real-time paths: the module calls writeDuty()
// and stop() inside real-time ticks and from a monitor thread, so nothing on
// those paths may allocate or block.

#include "core_os/types.hpp"
#include "mod_servo/hardware.hpp"
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>

namespace fake_servo_hw {

inline constexpr core_os::Err kErrNotFound = 0x105; // ESP_ERR_NOT_FOUND
inline constexpr core_os::Err kDriverError = 0x103; // ESP_ERR_INVALID_STATE
inline constexpr core_os::Err kErrBusy = 0x103;     // ESP_ERR_INVALID_STATE: channel taken, timer at another frequency
inline constexpr core_os::Err kErrInvalidArg = 0x102; // ESP_ERR_INVALID_ARG: no such channel or timer
inline constexpr size_t kMaxChannels = 8;
inline constexpr size_t kMaxTimers = 4;

struct Timer {
    bool in_use = false;
    uint16_t freq_hz = 0;
    uint8_t ref_count = 0;
};

struct Channel {
    uint8_t pwm_pin = 0;
    uint16_t pwm_freq_hz = 0;
    int timer_index = -1;
    std::atomic<bool> open{false};
    std::atomic<bool> stopped{true};
    std::atomic<uint32_t> duty_ticks{0}; // last successful write
    std::atomic<uint32_t> writes{0};
    std::atomic<uint32_t> stops{0};
    std::atomic<bool> fail_write{false};
    std::atomic<bool> fail_stop{false};
    std::atomic<uint32_t> fallback_ticks{0}; // the last setFallback() value
    std::atomic<uint32_t> fallbacks{0};      // setFallback() calls
    std::atomic<uint32_t> polls{0};          // poll() calls
    using WriteHook = void (*)(void *);
    /// One-shot: called inside writeDuty() right before the write lands, to
    /// inject a concurrent emergencyStop() inside the exact race window.
    std::atomic<WriteHook> during_write{nullptr};
    std::atomic<void *> during_write_ctx{nullptr};

    /// Effective ticks driven on the pin now: zero while stopped.
    uint32_t effectiveTicks() const { return stopped.load() ? 0U : duty_ticks.load(); }
};

/// Active channel slots (0..7) and timer slots (0..3).
extern std::array<Channel, kMaxChannels> channels;
extern std::array<Timer, kMaxTimers> timers;
extern size_t open_channel_count;
extern size_t total_opens;
/// One-shot error returned by the next openServoPwm() (0: normal pool allocation).
extern core_os::Err fail_next_open;

/// Forget every channel and timer. Call with no servo instances alive.
void reset();

/// Number of timers currently allocated (`in_use == true`).
size_t activeTimerCount();

} // namespace fake_servo_hw
