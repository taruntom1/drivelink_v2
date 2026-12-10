#pragma once

/// The aux link channel model (docs/protocol/aux-link.md): channel classes,
/// their CONFIGURE records and the sizes of their cyclic fields, the layout a
/// channel list gives, and the pin capabilities HELLO reports.

#include <array>
#include <cstddef>
#include <cstdint>

#include "drivelink/protocol/aux_link/frame.hpp"

namespace drivelink::protocol::aux_link {

/// Most channels one aux serves. Force and fault bits are u16 masks.
inline constexpr size_t kMaxChannels = 16;

/// Wire values; never renumber. 0 is not a class.
enum class ChannelClass : uint8_t {
    Motor = 1,   ///< PWM/DIR motor output (`actuator.aux_pwm_dir`)
    Encoder = 2, ///< quadrature encoder counter (`feedback.aux_quadrature`)
    Servo = 3,   ///< servo pulse output (`actuator.aux_servo_pwm`)
    ClosedLoop = 4, ///< combined motor and encoder (`controller.aux_cascade_pid`)
};

constexpr bool isChannelClass(uint8_t value) { return value >= 1U && value <= 4U; }
constexpr bool isMotorChannel(ChannelClass cls) { return cls == ChannelClass::Motor || cls == ChannelClass::ClosedLoop; }

enum class Telemetry : uint8_t { Basic = 0, Full = 1 };

constexpr bool isTelemetry(Telemetry value) { return value == Telemetry::Basic || value == Telemetry::Full; }

inline constexpr size_t kClosedLoopCommandBytes = 9; // mode u8, setpoint f32, command counter u32
inline constexpr size_t kClosedLoopBasicStateBytes = 17; // four f32 signals, flags u8
inline constexpr size_t kClosedLoopFullStateBytes = kClosedLoopBasicStateBytes + 40; // ten more f32 signals

/// Bytes of a channel's field set in the cyclic command.
constexpr size_t commandFieldBytes(ChannelClass cls)
{
    switch (cls) {
    case ChannelClass::Motor:
        return 2; // duty i16
    case ChannelClass::Servo:
        return 4; // output_us u16, fallback_us u16
    case ChannelClass::Encoder:
        return 0;
    case ChannelClass::ClosedLoop:
        return kClosedLoopCommandBytes;
    }
    return 0;
}

/// Bytes of a channel's field set in the cyclic state.
constexpr size_t stateFieldBytes(ChannelClass cls, Telemetry telemetry = Telemetry::Basic)
{
    switch (cls) {
    case ChannelClass::Encoder:
        return 8; // count i32, sample_offset_us u32
    case ChannelClass::ClosedLoop:
        return telemetry == Telemetry::Full ? kClosedLoopFullStateBytes : kClosedLoopBasicStateBytes;
    case ChannelClass::Motor:
    case ChannelClass::Servo:
        return 0;
    }
    return 0;
}

/// Cyclic header payload bytes, before the channel fields.
inline constexpr size_t kCommandHeaderBytes = 7; // arm_gen u16, flags u8, force_mask u16, epoch u16
inline constexpr size_t kStateHeaderBytes = 7;   // session_id u16, epoch u16, status u8, fault_mask u16

/// The channel list both sides agreed at CONFIGURE, in channel order. It
/// fixes the length and field order of both cyclic images. The default
/// layout is empty: the image until START.
class Layout {
public:
    /// Append a channel. False (no change) when full or not a class.
    bool add(ChannelClass cls, Telemetry telemetry = Telemetry::Basic)
    {
        if (m_count >= kMaxChannels || !isChannelClass(static_cast<uint8_t>(cls)) || !isTelemetry(telemetry) ||
            (cls != ChannelClass::ClosedLoop && telemetry != Telemetry::Basic)) {
            return false;
        }
        m_channels[m_count++] = {cls, telemetry};
        return true;
    }

    void clear() { m_count = 0; }
    size_t size() const { return m_count; }
    bool empty() const { return m_count == 0; }
    ChannelClass at(size_t index) const { return m_channels[index].cls; }
    Telemetry telemetryAt(size_t index) const { return m_channels[index].telemetry; }

    size_t commandPayloadBytes() const
    {
        size_t n = kCommandHeaderBytes;
        for (size_t i = 0; i < m_count; ++i) {
            n += commandFieldBytes(at(i));
        }
        return n;
    }

    size_t statePayloadBytes() const
    {
        size_t n = kStateHeaderBytes;
        for (size_t i = 0; i < m_count; ++i) {
            n += stateFieldBytes(at(i), telemetryAt(i));
        }
        return n;
    }

    size_t commandFrameBytes() const { return frameBytes(commandPayloadBytes()); }
    size_t stateFrameBytes() const { return frameBytes(statePayloadBytes()); }

    friend bool operator==(const Layout &a, const Layout &b)
    {
        if (a.m_count != b.m_count) {
            return false;
        }
        for (size_t i = 0; i < a.m_count; ++i) {
            if (a.m_channels[i] != b.m_channels[i]) {
                return false;
            }
        }
        return true;
    }

private:
    struct Entry {
        ChannelClass cls{};
        Telemetry telemetry = Telemetry::Basic;
        bool operator==(const Entry &) const = default;
    };
    std::array<Entry, kMaxChannels> m_channels{};
    size_t m_count = 0;
};

/// Frame size of the empty image, the same both ways (13 bytes).
inline constexpr size_t kEmptyCyclicFrameBytes = frameBytes(kCommandHeaderBytes);
static_assert(kCommandHeaderBytes == kStateHeaderBytes);

/// Protocol ceilings. State is sized for four full closed-loop channels or
/// a mix of equivalent size. A peer can advertise smaller limits in HELLO.
inline constexpr size_t kMaxCommandFrameBytes =
    frameBytes(kCommandHeaderBytes + kMaxChannels * kClosedLoopCommandBytes);
inline constexpr size_t kMaxStateFrameBytes = frameBytes(kStateHeaderBytes + 4U * kClosedLoopFullStateBytes);

// ---- CONFIGURE records: the hardware setup of each class -------------------

struct MotorConfig {
    uint8_t pwm_pin = 0;
    uint8_t dir_pin = 0;
    uint32_t pwm_freq_hz = 0;
};

struct EncoderConfig {
    uint8_t pin_a = 0;
    uint8_t pin_b = 0;
    bool pullup = false;
    uint16_t glitch_ns = 0;
};

struct ServoConfig {
    uint8_t pwm_pin = 0;
    uint16_t pwm_freq_hz = 0;
};

/// One channel's CONFIGURE record. ClosedLoop combines the motor and encoder
/// records with a control rate and telemetry level.
struct ChannelConfig {
    ChannelClass cls = ChannelClass::Motor;
    MotorConfig motor;
    EncoderConfig encoder;
    ServoConfig servo;
    uint16_t control_hz = 0;
    Telemetry telemetry = Telemetry::Basic;
};

/// Record body bytes after the class byte.
constexpr size_t configBodyBytes(ChannelClass cls)
{
    switch (cls) {
    case ChannelClass::Motor:
        return 6; // pwm_pin, dir_pin, pwm_freq_hz u32
    case ChannelClass::Encoder:
        return 5; // pin_a, pin_b, flags (bit0 pullup), glitch_ns u16
    case ChannelClass::Servo:
        return 3; // pwm_pin, pwm_freq_hz u16
    case ChannelClass::ClosedLoop:
        return 14; // motor (6), encoder (5), control_hz u16, telemetry u8
    }
    return 0;
}

// ---- Pin capabilities (HELLO) ----------------------------------------------

/// What a pin can do for a channel, as a bit mask. Wire values.
namespace pin_function {
inline constexpr uint8_t kMotorPwm = 0x01;
inline constexpr uint8_t kMotorDir = 0x02;
inline constexpr uint8_t kEncoderA = 0x04;
inline constexpr uint8_t kEncoderB = 0x08;
inline constexpr uint8_t kServoPwm = 0x10;
inline constexpr uint8_t kAll = 0x1F;
} // namespace pin_function

/// The peripheral a capability uses. Wire values; 0 is not a kind.
enum class PeripheralKind : uint8_t {
    Gpio = 1,  ///< a plain output (motor DIR)
    Timer = 2, ///< an STM32 timer channel
    Mcpwm = 3, ///< an ESP32 MCPWM operator
    Pcnt = 4,  ///< an ESP32 pulse counter unit
    Ledc = 5,  ///< an ESP32 LEDC channel
};

constexpr bool isPeripheralKind(uint8_t value) { return value >= 1U && value <= 5U; }

/// `unit` or `channel` value meaning "any": the peripheral is routed through a
/// pin matrix (ESP32), so the aux picks a free one at CONFIGURE.
inline constexpr uint8_t kAnyUnit = 0xFF;

} // namespace drivelink::protocol::aux_link
