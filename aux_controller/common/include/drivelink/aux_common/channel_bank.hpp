#pragma once

/// The aux's channels and their safety rules (design §4.4, §6.1, §6.2):
///
/// - **Off until commanded.** After start() every output is off: a motor
///   needs a command with its force bit clear (and after a watchdog trip a
///   newer arm generation), a servo a nonzero output pulse.
/// - **Force bits.** A motor runs only while its force bit is clear, the
///   watchdog latch is clear and its hardware opened; otherwise its PWM is low.
/// - **Watchdog trip.** Every motor's PWM goes low and the driver enable
///   drops; servos output their fallback pulse until commands return. Motors
///   stay forced while the latch holds (see Watchdog).
/// - **Reversal rule.** On a sign change the motor writes zero, holds it for
///   at least one PWM period, then changes DIR and applies the new duty,
///   whatever commands arrive meanwhile. poll() finishes a reversal whose
///   period ended between commands. After start() DIR counts as unknown, so
///   the first nonzero output also waits one period from start().
/// - **Driver enable.** On only while configured, the latch clear and at
///   least one motor released; switched on before a motor's PWM and off after
///   every PWM is low.
/// - **Faults.** A channel whose hardware fails to open keeps its fault bit
///   and stays off until the next start(); it never toggles.
///
/// No allocation; every call is bounded.

#include <array>
#include <cstdint>
#include <optional>
#include <span>

#include "drivelink/aux_common/closed_loop.hpp"
#include "drivelink/aux_common/configure_check.hpp"
#include "drivelink/aux_common/hal.hpp"
#include "drivelink/aux_common/time.hpp"
#include "drivelink/aux_common/watchdog.hpp"
#include "drivelink/protocol/aux_link/cyclic.hpp"

namespace drivelink::aux_common {

class ChannelBank {
public:
    explicit ChannelBank(Hal &hal) : m_hal(hal) {}

    /// Apply an accepted plan (START): close the current channels, open the
    /// plan's with every output off, and start the watchdog with its timeout.
    /// A latched trip stays latched.
    void start(const Plan &plan, TimeUs now, std::span<const link::ClosedLoopParams> params = {});

    /// Drop the configuration: close every channel, the driver enable off, the
    /// watchdog disabled and its latch cleared.
    void stop();

    bool configured() const { return m_configured; }

    /// Every valid command, of either image, with its arm generation: feeds
    /// the watchdog. Call it before apply().
    void feed(TimeUs now, uint16_t arm_gen) { m_watchdog.feed(now, arm_gen); }

    /// A valid command for the configured layout and epoch: drive the
    /// channels. Ignored while unconfigured.
    void apply(const link::CyclicCommand &command, TimeUs now);

    /// Check the watchdog and finish due reversals. Call it on every
    /// exchange and from a timer, at least once per PWM period of the slowest
    /// motor for timely reversals and often enough for the timeout.
    void poll(TimeUs now);

    struct ControlTiming {
        uint32_t ticks = 0;
        uint32_t missed = 0;
        uint32_t max_lateness_us = 0;
    };

    struct ControlUpdate {
        uint8_t channel;
        const link::ClosedLoopParams *params; ///< nullptr resets the histories
    };

    /// Timer work, after poll() has checked the watchdog. Returns true if the
    /// optional operation was applied on the addressed channel's control tick.
    bool serviceControl(TimeUs now, const ControlUpdate *update = nullptr);
    std::optional<TimeUs> nextControlDeadline(TimeUs now) const;
    const ControlTiming &controlTiming() const { return m_control_timing; }

    /// Fill current encoder counts and the last completed control samples.
    void readState(link::CyclicState &state);

    /// STATUS bit 0.
    bool watchdogTripped() const { return m_watchdog.latched(); }
    uint32_t watchdogTrips() const { return m_watchdog.trips(); }
    uint16_t faultMask() const { return m_fault_mask; }
    /// A motor's force bit is clear and it may run: CONFIGURE and START are
    /// refused while this holds.
    bool anyMotorReleased() const;
    bool driverEnabled() const { return m_enable; }
    const Watchdog &watchdog() const { return m_watchdog; }

private:
    struct Motor {
        uint32_t period_us = 0;
        uint16_t magnitude = 0;   ///< applied
        bool reverse = false;     ///< the DIR level last written with a nonzero magnitude
        bool dir_known = false;   ///< false after start(): the first drive waits a period
        TimeUs zero_since = 0;    ///< when the output last went to zero
        /// A whole PWM period has passed at zero since zero_since: poll()
        /// latches it, so a zero older than 2^31 µs never reads as "not yet".
        bool zero_settled = false;
        bool released = false;    ///< force bit clear, latch clear
        bool pending = false;     ///< a reversal waits for its zero period
        int16_t target = 0;       ///< the duty the reversal applies
    };

    struct Channel {
        link::ChannelClass cls = link::ChannelClass::Motor;
        bool open = false;
        Motor motor;
        uint16_t output_us = 0;
        uint16_t fallback_us = 0;
    };

    void closeAll();
    void driveMotor(uint8_t index, int16_t duty, TimeUs now);
    /// The output went to zero at `now`: the reversal rule's period starts.
    static void startZero(Motor &m, TimeUs now);
    /// The output has been zero for at least one PWM period.
    static bool zeroDone(Motor &m, TimeUs now);
    void writeMotor(uint8_t index, uint16_t magnitude, bool reverse);
    void stopMotor(uint8_t index, TimeUs now);
    void updateEnable(bool turn_on);
    bool wantEnable() const;

    Hal &m_hal;
    Watchdog m_watchdog;
    std::array<Channel, link::kMaxChannels> m_channels{};
    std::array<ClosedLoop, link::kMaxChannels> m_control{};
    ControlTiming m_control_timing;
    uint8_t m_count = 0;
    uint16_t m_fault_mask = 0;
    bool m_configured = false;
    bool m_enable = false;
};

} // namespace drivelink::aux_common
