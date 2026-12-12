#pragma once

// aux_common's Hal on the ESP32-S3, over the firmware's own drivers:
// motor_hal (MCPWM PWM + GPIO DIR), rotary_encoder_hal (PCNT, 4x quadrature,
// glitch filter) and servo_hal (LEDC). Their pools are the board's pools
// (boards/devkit.hpp): each open takes the unit the plan resolved for its
// pin (`Resource::unit`; for a servo, `freq_slot` is its LEDC timer, D-68),
// so a plan CONFIGURE accepted always fits; an open the hardware refuses
// anyway gives the channel its fault bit.
//
// Called only from the link task. Opens and closes allocate the drivers'
// handles (START and dropped configurations only); writes and reads don't.
// A close puts the channel's pins back to their reset state: input, no
// pull-up, a weak pull-down (as servo_hal releases its pin), so high-Z reads
// as off.

#include <array>
#include <atomic>
#include <cstdint>
#include <optional>

#include "aux_s3/s3_board.hpp"
#include "drivelink/aux_common/hal.hpp"
#include "encoder.hpp"
#include "esp_err.h"
#include "esp_motor.hpp"
#include "esp_servo.hpp"

namespace aux_s3 {

class S3Hal final : public drivelink::aux_common::Hal {
public:
    explicit S3Hal(const S3Board &board) : m_board(board) {}

    /// The driver enable as an output, low (off), and the straps as inputs
    /// with pull-downs (an unfitted strap reads 0). Call once at boot,
    /// before LinkSlave::init().
    esp_err_t init();

    bool motorOpen(uint8_t channel, const drivelink::aux_common::ResolvedChannel &resolved) override;
    void motorWrite(uint8_t channel, uint16_t magnitude, bool reverse) override;
    void motorClose(uint8_t channel) override;

    bool encoderOpen(uint8_t channel, const drivelink::aux_common::ResolvedChannel &resolved) override;
    int32_t encoderRead(uint8_t channel) override;
    bool encoderSample(uint8_t channel, int32_t &count) override;
    void encoderClose(uint8_t channel) override;

    bool servoOpen(uint8_t channel, const drivelink::aux_common::ResolvedChannel &resolved) override;
    void servoWrite(uint8_t channel, uint16_t pulse_us) override;
    void servoClose(uint8_t channel) override;

    void setDriverEnable(bool on) override;
    uint8_t readStraps() override;

    /// Driver errors on writes and reads, and refused opens. Failed
    /// closed-loop encoder samples also reach the bank's feedback fault path.
    const std::atomic<uint32_t> &writeErrors() const { return m_write_errors; }
    const std::atomic<uint32_t> &openFailures() const { return m_open_failures; }

private:
    static constexpr size_t kChannels = drivelink::protocol::aux_link::kMaxChannels;

    struct MotorSlot {
        std::optional<motor_hal::Motor> motor;
        uint8_t pwm_pin = 0;
        uint8_t dir_pin = 0;
    };
    struct EncoderSlot {
        std::optional<rotary_encoder_hal::Encoder> encoder;
        uint8_t pin_a = 0;
        uint8_t pin_b = 0;
        int32_t last = 0;
    };
    struct ServoSlot {
        std::optional<servo_hal::Servo> servo;
        uint16_t freq_hz = 0;
    };

    void countError(esp_err_t err)
    {
        if (err != ESP_OK) {
            m_write_errors.fetch_add(1, std::memory_order_relaxed);
        }
    }

    const S3Board &m_board;
    std::array<MotorSlot, kChannels> m_motors{};
    std::array<EncoderSlot, kChannels> m_encoders{};
    std::array<ServoSlot, kChannels> m_servos{};
    std::atomic<uint32_t> m_write_errors{0};
    std::atomic<uint32_t> m_open_failures{0};
};

} // namespace aux_s3
