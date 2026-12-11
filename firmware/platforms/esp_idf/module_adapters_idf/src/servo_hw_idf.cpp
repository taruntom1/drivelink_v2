// Device backend of mod_servo/hardware.hpp over servo_hal (ESP32-S3 LEDC).
// The HAL constructor logs its own failures; the module reports them through
// actuator_servo_pwm.InitFailed.
#include "mod_servo/hardware.hpp"
#include "esp_servo.hpp"

namespace mod_servo::hw {
namespace {

static_assert(servo_hal::kDutyResolutionBits == kDutyResolutionBits,
              "servo_hal resolution must match mod_servo hardware seam");
static_assert(servo_hal::kMaxDutyTicks == kMaxDutyTicks,
              "servo_hal max duty ticks must match mod_servo hardware seam");

class IdfServoOutput final : public ServoOutput {
public:
    IdfServoOutput(uint8_t unit, uint8_t ledc_timer, uint8_t pwm_pin, uint16_t pwm_freq_hz)
        : m_servo(static_cast<gpio_num_t>(pwm_pin), unit, ledc_timer, pwm_freq_hz) {}

    core_os::Err initError() const { return m_servo.initError(); }
    core_os::Err writeDuty(uint32_t duty_ticks) override { return m_servo.writeDuty(duty_ticks); }
    core_os::Err stop() override { return m_servo.stop(); }
    uint32_t resolutionBits() const override { return m_servo.resolutionBits(); }

private:
    servo_hal::Servo m_servo; // destructor stops pulses and releases channel/timer
};

static_assert(sizeof(IdfServoOutput) <= 64, "IdfServoOutput exceeds expected RAM budget");

} // namespace

std::unique_ptr<ServoOutput> openServoPwm(uint8_t unit, uint8_t ledc_timer, uint8_t pwm_pin, uint16_t pwm_freq_hz,
                                          core_os::Err &err)
{
    auto out = std::make_unique<IdfServoOutput>(unit, ledc_timer, pwm_pin, pwm_freq_hz);
    err = out->initError();
    if (err != ESP_OK) {
        return nullptr;
    }
    return out;
}

} // namespace mod_servo::hw
