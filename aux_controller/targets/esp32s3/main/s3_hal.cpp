#include "s3_hal.hpp"

#include "aux_s3/hal_math.hpp"
#include "driver/gpio.h"
#include "esp_log.h"

namespace aux_s3 {
namespace {

const char *const TAG = "aux_hal";

namespace ac = drivelink::aux_common;

gpio_num_t gpio(uint8_t pin) { return static_cast<gpio_num_t>(pin); }

/// Back to the reset state: input, no pull-up, a weak pull-down.
void releasePin(uint8_t pin)
{
    (void)gpio_reset_pin(gpio(pin));
    (void)gpio_pullup_dis(gpio(pin));
    (void)gpio_pulldown_en(gpio(pin));
}

} // namespace

esp_err_t S3Hal::init()
{
    const ac::Board &b = m_board.board;
    if (b.driver_enable_pin != ac::kNoPin) {
        const gpio_num_t en = gpio(b.driver_enable_pin);
        (void)gpio_set_level(en, 0); // before the pin becomes an output
        gpio_config_t cfg = {};
        cfg.pin_bit_mask = 1ULL << b.driver_enable_pin;
        cfg.mode = GPIO_MODE_OUTPUT;
        cfg.pull_up_en = GPIO_PULLUP_DISABLE;
        cfg.pull_down_en = GPIO_PULLDOWN_ENABLE;
        cfg.intr_type = GPIO_INTR_DISABLE;
        esp_err_t err = gpio_config(&cfg);
        if (err == ESP_OK) {
            err = gpio_set_level(en, 0);
        }
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "driver enable GPIO %u: %s", b.driver_enable_pin, esp_err_to_name(err));
            return err;
        }
    }
    for (uint8_t pin : b.strap_pins) {
        gpio_config_t cfg = {};
        cfg.pin_bit_mask = 1ULL << pin;
        cfg.mode = GPIO_MODE_INPUT;
        cfg.pull_up_en = GPIO_PULLUP_DISABLE;
        cfg.pull_down_en = GPIO_PULLDOWN_ENABLE;
        cfg.intr_type = GPIO_INTR_DISABLE;
        const esp_err_t err = gpio_config(&cfg);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "strap GPIO %u: %s", pin, esp_err_to_name(err));
            return err;
        }
    }
    return ESP_OK;
}

bool S3Hal::motorOpen(uint8_t channel, const ac::ResolvedChannel &resolved)
{
    if (channel >= kChannels) {
        return false;
    }
    MotorSlot &slot = m_motors[channel];
    const auto &cfg = resolved.config.motor;
    // Forced low while the timer, operator and actions are set up, then
    // released at a zero compare value: PWM low until the first write.
    slot.motor.emplace(resolved.pins[0].unit, gpio(cfg.pwm_pin), gpio(cfg.dir_pin), cfg.pwm_freq_hz,
                       motor_hal::Motor::Options{.start_forced = true});
    slot.pwm_pin = cfg.pwm_pin;
    slot.dir_pin = cfg.dir_pin;
    esp_err_t err = slot.motor->initError();
    if (err == ESP_OK) {
        err = slot.motor->write(0.0f);
    }
    if (err == ESP_OK) {
        err = slot.motor->releaseForce();
    }
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "motor %u (PWM %u, DIR %u, %lu Hz) refused: %s", channel, cfg.pwm_pin, cfg.dir_pin,
                 static_cast<unsigned long>(cfg.pwm_freq_hz), esp_err_to_name(err));
        slot.motor.reset();
        releasePin(cfg.pwm_pin);
        releasePin(cfg.dir_pin);
        m_open_failures.fetch_add(1, std::memory_order_relaxed);
        return false;
    }
    return true;
}

void S3Hal::motorWrite(uint8_t channel, uint16_t magnitude, bool reverse)
{
    if (channel < kChannels && m_motors[channel].motor) {
        countError(m_motors[channel].motor->write(motorSpeed(magnitude, reverse)));
    }
}

void S3Hal::motorClose(uint8_t channel)
{
    if (channel >= kChannels || !m_motors[channel].motor) {
        return;
    }
    MotorSlot &slot = m_motors[channel];
    (void)slot.motor->forceLow();
    slot.motor.reset(); // writes 0 and frees the MCPWM operator
    releasePin(slot.pwm_pin);
    releasePin(slot.dir_pin);
}

bool S3Hal::encoderOpen(uint8_t channel, const ac::ResolvedChannel &resolved)
{
    if (channel >= kChannels) {
        return false;
    }
    EncoderSlot &slot = m_encoders[channel];
    const auto &cfg = resolved.config.encoder;
    // A closed loop's encoder pins follow its PWM and DIR pins.
    const bool closed = resolved.config.cls == drivelink::protocol::aux_link::ChannelClass::ClosedLoop;
    const ac::Resource &counter = resolved.pins[closed ? 2 : 0];
    slot.encoder.emplace(counter.unit, gpio(cfg.pin_a), gpio(cfg.pin_b), cfg.glitch_ns,
                         rotary_encoder_hal::Encoder::Options{.pullup = cfg.pullup});
    slot.pin_a = cfg.pin_a;
    slot.pin_b = cfg.pin_b;
    slot.last = 0;
    esp_err_t err = slot.encoder->initError();
    if (err == ESP_OK) {
        err = slot.encoder->readCount(slot.last);
    }
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "encoder %u (A %u, B %u) refused: %s", channel, cfg.pin_a, cfg.pin_b, esp_err_to_name(err));
        slot.encoder.reset();
        releasePin(cfg.pin_a);
        releasePin(cfg.pin_b);
        m_open_failures.fetch_add(1, std::memory_order_relaxed);
        return false;
    }
    return true;
}

int32_t S3Hal::encoderRead(uint8_t channel)
{
    int32_t count = 0;
    (void)encoderSample(channel, count);
    return count; // raw encoder telemetry repeats the last successful count
}

bool S3Hal::encoderSample(uint8_t channel, int32_t &count)
{
    if (channel >= kChannels || !m_encoders[channel].encoder) {
        return false;
    }
    EncoderSlot &slot = m_encoders[channel];
    int32_t next = 0;
    const esp_err_t err = slot.encoder->readCount(next);
    countError(err);
    if (err == ESP_OK) {
        slot.last = next;
    }
    count = slot.last;
    return err == ESP_OK;
}

void S3Hal::encoderClose(uint8_t channel)
{
    if (channel >= kChannels || !m_encoders[channel].encoder) {
        return;
    }
    EncoderSlot &slot = m_encoders[channel];
    slot.encoder.reset();
    releasePin(slot.pin_a);
    releasePin(slot.pin_b);
}

bool S3Hal::servoOpen(uint8_t channel, const ac::ResolvedChannel &resolved)
{
    if (channel >= kChannels) {
        return false;
    }
    ServoSlot &slot = m_servos[channel];
    const auto &cfg = resolved.config.servo;
    // The plan's channel and timer (its frequency slot) for the pin.
    slot.servo.emplace(gpio(cfg.pwm_pin), resolved.pins[0].unit, resolved.pins[0].freq_slot,
                       cfg.pwm_freq_hz); // starts stopped (low)
    slot.freq_hz = cfg.pwm_freq_hz;
    const esp_err_t err = slot.servo->initError();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "servo %u (PWM %u, %u Hz) refused: %s", channel, cfg.pwm_pin, cfg.pwm_freq_hz,
                 esp_err_to_name(err));
        slot.servo.reset(); // releases its pin as at reset
        m_open_failures.fetch_add(1, std::memory_order_relaxed);
        return false;
    }
    return true;
}

void S3Hal::servoWrite(uint8_t channel, uint16_t pulse_us)
{
    if (channel >= kChannels || !m_servos[channel].servo) {
        return;
    }
    ServoSlot &slot = m_servos[channel];
    if (pulse_us == 0) {
        countError(slot.servo->stop());
    } else {
        countError(slot.servo->writeDuty(servoDutyTicks(pulse_us, slot.freq_hz)));
    }
}

void S3Hal::servoClose(uint8_t channel)
{
    if (channel < kChannels) {
        m_servos[channel].servo.reset(); // stops the pulses and releases the pin
    }
}

void S3Hal::setDriverEnable(bool on)
{
    const uint8_t pin = m_board.board.driver_enable_pin;
    if (pin != ac::kNoPin) {
        countError(gpio_set_level(gpio(pin), on ? 1U : 0U));
    }
}

uint8_t S3Hal::readStraps()
{
    uint8_t levels = 0;
    size_t i = 0;
    for (uint8_t pin : m_board.board.strap_pins) {
        if (gpio_get_level(gpio(pin)) != 0) {
            levels = static_cast<uint8_t>(levels | (1U << i));
        }
        ++i;
    }
    return levels;
}

} // namespace aux_s3
