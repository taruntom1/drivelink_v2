# servo_hal

A move-only wrapper for one positional RC PWM servo output on the ESP32-S3 LEDC peripheral. `actuator.servo_pwm` ([mod_servo](../../../components/mod_servo/README.md)) uses it through `mod_servo/hardware.hpp`; no other code drives LEDC servos.

## API ([`esp_servo.hpp`](include/esp_servo.hpp))

| Call | Contract |
|---|---|
| `Servo(pwm_gpio, channel, timer, pwm_freq_hz)` | Takes LEDC low-speed channel `channel` (0..7) on 14-bit timer `timer` (0..3), configured for `pwm_freq_hz` (`50..333 Hz`) or shared when it runs at that frequency already, configuring the channel at duty 0 and immediately calling `ledc_stop(..., 0)` so the output starts forced low. Setup only: the pool is guarded by a FreeRTOS mutex. |
| `isValid()`, `initError()` | `initError()` returns `ESP_OK` when valid, `ESP_ERR_INVALID_ARG` for a non-output or already-claimed GPIO, a channel or timer out of range or an out-of-range frequency, `ESP_ERR_INVALID_STATE` when the channel is taken, the timer runs at another frequency or for a moved-from object, or the driver error. |
| `writeDuty(duty_ticks)` | Writes a 14-bit duty tick count in `[0, 16383]` (`ledc_set_duty` + `ledc_update_duty`) and re-enables PWM output after `stop()`. Returns `ESP_ERR_INVALID_ARG` above `16383`. Non-blocking, allocation-free, non-logging; serialized against `stop()` with a per-channel spinlock. |
| `stop()` | Forces the PWM output idle-low (`ledc_stop(..., 0)`). Idempotent, non-blocking, allocation-free, non-logging; serialized against `writeDuty()` with a per-channel spinlock. |
| `resolutionBits()` | Returns `14`. |
| Destructor | Calls `stop()`, resets the GPIO (disconnecting LEDC from the GPIO matrix, revoking IDF's GPIO reservation, and leaving the pad weakly pulled low), frees the channel slot, and pauses/deconfigures the timer when its reference count drops to zero. |

Calls on an invalid or moved-from object return `ESP_ERR_INVALID_STATE`.

## Resources & LEDC Pool

- **No MCPWM contention**: uses ESP32-S3 LEDC (`LEDC_LOW_SPEED_MODE`, the sole speed mode on ESP32-S3), leaving MCPWM completely free for `actuator.pwm_dir` ([motor_hal](../motor_hal/README.md)).
- **Channel pool**: 8 owned slots (`LEDC_CHANNEL_0..LEDC_CHANNEL_7`), supporting up to 8 concurrent servo instances. The caller names the channel (D-87); the pool never picks one and passes the index to IDF as it is.
- **Reference-counted timer pool**: 4 slots (`LEDC_TIMER_0..LEDC_TIMER_3`), named by the caller (the servo's `ledc_timer`, D-70). Servos that name one timer share it at one frequency; a timer at another frequency is refused. Up to 4 distinct frequencies can run simultaneously. When the last channel referencing a timer is destroyed, the timer is paused (`ledc_timer_pause`) and deconfigured (`ledc_timer_config` with `deconfigure = true`).
- **Setup rollback**: any partial allocation failure rolls back the channel slot, GPIO, and timer reference count cleanly under the pool mutex.

## 14-Bit Resolution Table

All timers run at 14-bit resolution (`16384` counts per period) clocked from `LEDC_AUTO_CLK` (`APB_CLK`, 80 MHz on ESP32-S3; every frequency in `50..333 Hz` selects the same global clock without conflict):

| PWM frequency | Period | Time per tick (`period / 16384`) | Ticks for 1000–2000 µs span |
|---|---|---|---|
| 50 Hz (default) | 20 000 µs | 1.221 µs | 819 steps |
| 100 Hz | 10 000 µs | 0.610 µs | 1638 steps |
| 200 Hz | 5 000 µs | 0.305 µs | 3277 steps |
| 333 Hz (max) | 3 003 µs | 0.183 µs | 5456 steps |

## Concurrency Contract

- `writeDuty()` and `stop()` may run concurrently on different cores (for example, the owning loop task calling `writeDuty()` while the safety monitor calls `stop()` or `writeDuty(park_ticks)`).
- Each `Servo` holds a per-channel `portMUX_TYPE` spinlock. State and argument bounds are validated before entering the critical section so IDF's `ledc_set_duty`, `ledc_update_duty`, and `ledc_stop` never hit an error-logging branch while interrupts are masked.
- Because the LEDC fade service is never installed, `ledc_set_duty` performs no semaphore waits and only acquires IDF's internal `ledc_spinlock` for register writes; `ledc_update_duty` sets `sig_out_en = true` and latches the new duty (cleanly resuming output after `ledc_stop`). Lock ordering is strictly `Servo::Impl::mux -> ledc_spinlock` (< 1 µs critical section).

## Rules

- No Kconfig options: `pwm_pin` and `pwm_freq_hz` are module parameters of [`actuator.servo_pwm`](../../../../docs/protocol/types/actuator.servo_pwm.md).
- Never reports through `diag` and never uses `ESP_ERROR_CHECK`; returns `esp_err_t` so the calling module reports failures.
- Physical servo and oscilloscope verification are tracked in [Deferred hardware checks](../../../../plans/hardware-checklist.md).
