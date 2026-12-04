// The aux backends: the shared motor and servo logic's driver seams over a
// channel of a link.aux node (backends.hpp).

#include "mod_aux_link/backends.hpp"

#include <algorithm>
#include <cmath>
#include <utility>

namespace mod_aux_link {

// ---- RejectedFlag ------------------------------------------------------------

void RejectedFlag::update(bool rejected)
{
    if (rejected && !m_active) {
        core_os::raiseDiag(m_code, m_instance);
    } else if (!rejected && m_active) {
        core_os::clearDiag(m_code, m_instance);
    }
    m_active = rejected;
}

// ---- Motor -------------------------------------------------------------------

AuxPwmDirOutput::AuxPwmDirOutput(AuxLinkEngine &engine, Lifetime alive, size_t channel,
                                 const core_os::DiagCode &rejected, uint8_t instance)
    : m_engine(engine), m_alive(std::move(alive)), m_channel(channel), m_rejected(rejected, instance)
{
    m_engine.setDuty(m_channel, 0);
    m_engine.setForced(m_channel, true);
}

int16_t AuxPwmDirOutput::wireDuty(float duty)
{
    if (!std::isfinite(duty)) {
        return 0;
    }
    const float scaled = std::clamp(duty, -1.F, 1.F) * kDutyScale;
    return static_cast<int16_t>(std::lround(scaled));
}

core_os::Err AuxPwmDirOutput::write(float duty)
{
    if (!live()) {
        return core_os::kOk;
    }
    // The slot first, even on a faulted channel: the shared logic then
    // forces the motor (DriverFault), and the force bit overrides the duty.
    m_engine.setDuty(m_channel, wireDuty(duty));
    return m_engine.channelFault(m_channel) ? kChannelFault : core_os::kOk;
}

core_os::Err AuxPwmDirOutput::forceLow()
{
    if (live()) {
        m_engine.setForced(m_channel, true);
    }
    return core_os::kOk;
}

core_os::Err AuxPwmDirOutput::releaseForce()
{
    if (live()) {
        m_engine.setForced(m_channel, false);
    }
    return core_os::kOk;
}

void AuxPwmDirOutput::poll()
{
    if (live()) {
        m_rejected.update(m_engine.channelResult(m_channel) != link::ConfigResult::Ok);
    }
}

// ---- Encoder -----------------------------------------------------------------

AuxQuadratureCounter::AuxQuadratureCounter(AuxLinkEngine &engine, Lifetime alive, size_t channel,
                                           const core_os::DiagCode &rejected, uint8_t instance)
    : m_engine(engine), m_alive(std::move(alive)), m_channel(channel), m_rejected(rejected, instance)
{
}

core_os::Err AuxQuadratureCounter::read(mod_motor::hw::QuadratureSample &sample)
{
    if (!live()) {
        sample.fresh = false;
        return core_os::kOk;
    }
    const ChannelReading &r = m_engine.reading(m_channel);
    if (r.fault) {
        return kChannelFault;
    }
    if (!r.fresh) {
        sample.fresh = false;
        return core_os::kOk;
    }
    const uint32_t reset_count = m_engine.resetCount();
    const uint16_t epoch = m_engine.epoch();
    const auto raw = static_cast<uint32_t>(r.count);
    sample.restart = false;
    if (m_have_sample && (reset_count != m_reset_count || epoch != m_epoch)) {
        // The aux rebooted or reopened the channel: its count may have
        // restarted. This sample continues the last one (motion during the
        // gap is lost) and its time is no interval (design §4.6).
        m_offset = static_cast<uint32_t>(m_last_count) - raw;
        sample.restart = true;
    }
    m_last_count = static_cast<int32_t>(raw + m_offset);
    m_reset_count = reset_count;
    m_epoch = epoch;
    m_have_sample = true;
    sample.count = m_last_count;
    sample.time_us = r.sample_us;
    sample.fresh = true;
    return core_os::kOk;
}

void AuxQuadratureCounter::poll()
{
    if (live()) {
        m_rejected.update(m_engine.channelResult(m_channel) != link::ConfigResult::Ok);
    }
}

// ---- Servo -------------------------------------------------------------------

AuxServoOutput::AuxServoOutput(AuxLinkEngine &engine, Lifetime alive, size_t channel, uint16_t pwm_freq_hz,
                               const core_os::DiagCode &rejected, uint8_t instance)
    : m_engine(engine), m_alive(std::move(alive)), m_channel(channel), m_pwm_freq_hz(pwm_freq_hz),
      m_rejected(rejected, instance)
{
    m_engine.setServo(m_channel, 0, 0);
}

uint16_t AuxServoOutput::ticksToUs(uint32_t duty_ticks, uint16_t pwm_freq_hz)
{
    if (pwm_freq_hz == 0U || duty_ticks == 0U) {
        return 0;
    }
    // duty_ticks / 2^14 of the period 1e6 / f µs, rounded to the nearest µs.
    const uint64_t denom = static_cast<uint64_t>(pwm_freq_hz) << mod_servo::hw::kDutyResolutionBits;
    const uint64_t us = (static_cast<uint64_t>(duty_ticks) * 1'000'000U + denom / 2U) / denom;
    return static_cast<uint16_t>(std::min<uint64_t>(us, 0xFFFFU));
}

core_os::Err AuxServoOutput::writeDuty(uint32_t duty_ticks)
{
    if (duty_ticks > mod_servo::hw::kMaxDutyTicks) {
        return kChannelFault;
    }
    if (!live()) {
        return core_os::kOk;
    }
    m_engine.setServoOutput(m_channel, ticksToUs(duty_ticks, m_pwm_freq_hz));
    return m_engine.channelFault(m_channel) ? kChannelFault : core_os::kOk;
}

core_os::Err AuxServoOutput::stop()
{
    // The logic's destructor stops the output: the node may be gone already.
    if (!live()) {
        return core_os::kOk;
    }
    m_engine.setServoOutput(m_channel, 0);
    return m_engine.channelFault(m_channel) ? kChannelFault : core_os::kOk;
}

void AuxServoOutput::setFallback(uint32_t duty_ticks)
{
    if (live()) {
        m_engine.setServoFallback(m_channel, ticksToUs(duty_ticks, m_pwm_freq_hz));
    }
}

void AuxServoOutput::poll()
{
    if (live()) {
        m_rejected.update(m_engine.channelResult(m_channel) != link::ConfigResult::Ok);
    }
}

} // namespace mod_aux_link
