#include "drivelink/aux_common/channel_bank.hpp"

#include <algorithm>

namespace drivelink::aux_common {

namespace {

using link::ChannelClass;

/// One PWM period in µs, rounded up.
uint32_t periodUs(uint32_t freq_hz)
{
    return freq_hz == 0U ? 0U : (1000000U + freq_hz - 1U) / freq_hz;
}

uint16_t magnitudeOf(int16_t duty)
{
    const int32_t value = duty < 0 ? -static_cast<int32_t>(duty) : duty;
    return static_cast<uint16_t>(value > link::kDutyFullScale ? link::kDutyFullScale : value);
}

} // namespace

void ChannelBank::start(const Plan &plan, TimeUs now, std::span<const link::ClosedLoopParams> params)
{
    closeAll();
    m_fault_mask = 0;
    m_control_timing = {};
    m_count = plan.count <= link::kMaxChannels ? plan.count : static_cast<uint8_t>(link::kMaxChannels);
    for (uint8_t i = 0; i < m_count; ++i) {
        const ResolvedChannel &resolved = plan.channels[i];
        Channel &ch = m_channels[i];
        ch = Channel{};
        m_control[i] = ClosedLoop{};
        ch.cls = resolved.config.cls;
        switch (ch.cls) {
        case ChannelClass::Motor:
            ch.open = m_hal.motorOpen(i, resolved);
            ch.motor.period_us = periodUs(resolved.config.motor.pwm_freq_hz);
            startZero(ch.motor, now);
            break;
        case ChannelClass::Encoder:
            ch.open = m_hal.encoderOpen(i, resolved);
            break;
        case ChannelClass::Servo:
            ch.open = m_hal.servoOpen(i, resolved);
            break;
        case ChannelClass::ClosedLoop:
            if (i < params.size() && params[i].address.epoch == plan.epoch && resolved.config.control_hz != 0U) {
                m_control[i].start(resolved.config.control_hz, now, params[i]);
                if (m_hal.motorOpen(i, resolved)) {
                    ch.open = m_hal.encoderOpen(i, resolved);
                    if (!ch.open) {
                        m_hal.motorClose(i);
                    }
                }
                ch.motor.period_us = periodUs(resolved.config.motor.pwm_freq_hz);
                startZero(ch.motor, now);
            }
            break;
        }
        if (!ch.open) {
            m_fault_mask = static_cast<uint16_t>(m_fault_mask | (1U << i));
        }
    }
    m_configured = true;
    m_watchdog.configure(plan.timeout_ms, now);
}

void ChannelBank::stop()
{
    closeAll();
    m_configured = false;
    m_count = 0;
    m_fault_mask = 0;
    m_control_timing = {};
    m_watchdog.disable();
}

void ChannelBank::closeAll()
{
    // PWM low first, then the enable, then release the pins.
    for (uint8_t i = 0; i < m_count; ++i) {
        Channel &ch = m_channels[i];
        if (ch.open && link::isMotorChannel(ch.cls) && ch.motor.magnitude != 0U) {
            writeMotor(i, 0, ch.motor.reverse);
        }
        ch.motor.released = false;
        ch.motor.pending = false;
    }
    updateEnable(false);
    for (uint8_t i = 0; i < m_count; ++i) {
        Channel &ch = m_channels[i];
        if (!ch.open) {
            continue;
        }
        switch (ch.cls) {
        case ChannelClass::Motor:
            m_hal.motorClose(i);
            break;
        case ChannelClass::Encoder:
            m_hal.encoderClose(i);
            break;
        case ChannelClass::Servo:
            m_hal.servoClose(i);
            break;
        case ChannelClass::ClosedLoop:
            m_hal.encoderClose(i);
            m_hal.motorClose(i);
            break;
        }
        ch.open = false;
    }
}

void ChannelBank::apply(const link::CyclicCommand &command, TimeUs now)
{
    if (!m_configured) {
        return;
    }
    const bool latched = m_watchdog.latched();
    for (uint8_t i = 0; i < m_count; ++i) {
        Channel &ch = m_channels[i];
        if (ch.cls == ChannelClass::Motor) {
            const bool forced = (command.force_mask & (1U << i)) != 0U;
            ch.motor.released = ch.open && !forced && !latched;
        }
    }
    updateEnable(true);
    for (uint8_t i = 0; i < m_count; ++i) {
        Channel &ch = m_channels[i];
        if (!ch.open) {
            continue;
        }
        const link::ChannelCommand &cmd = command.channels[i];
        switch (ch.cls) {
        case ChannelClass::Motor:
            driveMotor(i, ch.motor.released ? cmd.duty : int16_t{0}, now);
            break;
        case ChannelClass::Servo:
            ch.fallback_us = cmd.fallback_us;
            if (cmd.output_us != ch.output_us) {
                ch.output_us = cmd.output_us;
                m_hal.servoWrite(i, ch.output_us);
            }
            break;
        case ChannelClass::Encoder:
            break;
        case ChannelClass::ClosedLoop:
            m_control[i].accept(cmd.closed_loop, command.arm_gen,
                                !latched && ((command.force_mask | m_fault_mask) & (1U << i)) == 0U);
            if (!m_control[i].active()) {
                stopMotor(i, now);
            }
            break;
        }
    }
    updateEnable(false);
}

void ChannelBank::poll(TimeUs now)
{
    if (m_watchdog.poll(now)) {
        // Trip: motors low, then the enable off, then servos to their fallback.
        for (uint8_t i = 0; i < m_count; ++i) {
            Channel &ch = m_channels[i];
            if (!link::isMotorChannel(ch.cls) || !ch.open) {
                continue;
            }
            stopMotor(i, now);
            if (ch.cls == ChannelClass::ClosedLoop) {
                m_control[i].force();
            }
        }
        updateEnable(false);
        for (uint8_t i = 0; i < m_count; ++i) {
            Channel &ch = m_channels[i];
            if (ch.cls == ChannelClass::Servo && ch.open && ch.output_us != ch.fallback_us) {
                ch.output_us = ch.fallback_us;
                m_hal.servoWrite(i, ch.output_us);
            }
        }
        return;
    }
    for (uint8_t i = 0; i < m_count; ++i) {
        Motor &m = m_channels[i].motor;
        if (!link::isMotorChannel(m_channels[i].cls) || m.magnitude != 0U) {
            continue;
        }
        // Checked on every poll, so an idle motor's zero settles long before
        // its age could wrap the clock and read as "not yet".
        const bool zero_done = zeroDone(m, now);
        if (m.pending && m.released && zero_done) {
            m.pending = false;
            writeMotor(i, magnitudeOf(m.target), m.target < 0);
        }
    }
}

void ChannelBank::stopMotor(uint8_t index, TimeUs now)
{
    m_channels[index].motor.released = false;
    driveMotor(index, 0, now);
}

bool ChannelBank::serviceControl(TimeUs now, const ControlUpdate *update)
{
    bool updated = false;
    for (uint8_t i = 0; i < m_count; ++i) {
        ClosedLoop &control = m_control[i];
        if (!control.scheduled() || !hasElapsed(now, control.deadline(), 0U)) {
            continue;
        }
        ++m_control_timing.ticks;
        m_control_timing.max_lateness_us =
            std::max(m_control_timing.max_lateness_us, elapsedUs(now, control.deadline()));
        m_control_timing.missed += control.advance(now);
        if (update != nullptr && i == update->channel) {
            if (update->params != nullptr) {
                control.setParams(*update->params);
            } else {
                control.resetIntegrators();
            }
            updated = true;
        }
        Channel &ch = m_channels[i];
        if (!ch.open) {
            continue;
        }
        const auto bit = static_cast<uint16_t>(1U << i);
        int32_t count = 0;
        if (!m_hal.encoderSample(i, count)) {
            m_fault_mask = static_cast<uint16_t>(m_fault_mask | bit);
            control.sampleFailed();
            stopMotor(i, now);
            continue;
        }
        m_fault_mask = static_cast<uint16_t>(m_fault_mask & ~bit);
        const int16_t duty = control.step(count, now);
        ch.motor.released = control.active() && !m_watchdog.latched();
        updateEnable(true);
        driveMotor(i, ch.motor.released ? duty : int16_t{0}, now);
    }
    updateEnable(false);
    return updated;
}

std::optional<TimeUs> ChannelBank::nextControlDeadline(TimeUs now) const
{
    std::optional<TimeUs> deadline;
    for (uint8_t i = 0; i < m_count; ++i) {
        const ClosedLoop &control = m_control[i];
        if (control.scheduled() && (!deadline || sinceUs(control.deadline(), now) < sinceUs(*deadline, now))) {
            deadline = control.deadline();
        }
    }
    return deadline;
}

void ChannelBank::startZero(Motor &m, TimeUs now)
{
    m.zero_since = now;
    m.zero_settled = false;
}

bool ChannelBank::zeroDone(Motor &m, TimeUs now)
{
    if (!m.zero_settled && hasElapsed(now, m.zero_since, m.period_us)) {
        m.zero_settled = true;
    }
    return m.zero_settled;
}

void ChannelBank::driveMotor(uint8_t index, int16_t duty, TimeUs now)
{
    Motor &m = m_channels[index].motor;
    if (duty == 0) {
        m.pending = false;
        if (m.magnitude != 0U) {
            writeMotor(index, 0, m.reverse);
            startZero(m, now);
        }
        return;
    }
    const bool reverse = duty < 0;
    const uint16_t magnitude = magnitudeOf(duty);
    if (m.dir_known && reverse == m.reverse) {
        m.pending = false;
        if (magnitude != m.magnitude) {
            writeMotor(index, magnitude, reverse);
        }
        return;
    }
    // A sign change: zero, at least one PWM period, then DIR and the duty.
    if (m.magnitude != 0U) {
        writeMotor(index, 0, m.reverse);
        startZero(m, now);
    }
    if (zeroDone(m, now)) {
        m.pending = false;
        writeMotor(index, magnitude, reverse);
    } else {
        m.pending = true;
        m.target = duty;
    }
}

void ChannelBank::writeMotor(uint8_t index, uint16_t magnitude, bool reverse)
{
    Motor &m = m_channels[index].motor;
    m_hal.motorWrite(index, magnitude, reverse);
    m.magnitude = magnitude;
    if (magnitude != 0U) {
        m.reverse = reverse;
        m.dir_known = true;
    }
}

void ChannelBank::readState(link::CyclicState &state)
{
    for (uint8_t i = 0; i < m_count; ++i) {
        if (m_channels[i].cls == ChannelClass::Encoder) {
            state.channels[i].count = m_channels[i].open ? m_hal.encoderRead(i) : 0;
        } else if (m_channels[i].cls == ChannelClass::ClosedLoop) {
            state.channels[i].closed_loop = m_control[i].state();
        }
    }
}

bool ChannelBank::anyMotorReleased() const
{
    for (uint8_t i = 0; i < m_count; ++i) {
        if (link::isMotorChannel(m_channels[i].cls) && m_channels[i].motor.released) {
            return true;
        }
    }
    return false;
}

bool ChannelBank::wantEnable() const
{
    return m_configured && !m_watchdog.latched() && anyMotorReleased();
}

void ChannelBank::updateEnable(bool turn_on)
{
    // Called with true before motor outputs change (it may only switch on)
    // and with false after (it may only switch off).
    const bool want = wantEnable();
    if (want != m_enable && want == turn_on) {
        m_enable = want;
        m_hal.setDriverEnable(want);
    }
}

} // namespace drivelink::aux_common
