# motor_hal

A move-only wrapper for one PWM+DIR DC motor driver on the ESP32-S3 MCPWM. `actuator.pwm_dir` ([mod_motor](../../../components/mod_motor/README.md)) uses it through `mod_motor/hardware.hpp`; no other code drives motors.

## API ([`esp_motor.hpp`](include/esp_motor.hpp))

| Call | Contract |
|---|---|
| `Motor(unit, pwm_gpio, dir_gpio, pwm_freq_hz[, {.start_forced}])` | Takes MCPWM unit `unit` (0..5), an operator and timer in its group, and the DIR GPIO. The PWM period is rounded to whole timer ticks. `start_forced` constructs the PWM output forced low. Setup only: the pool is mutex-guarded. |
| `isValid()`, `initError()` | `initError()` returns `ESP_OK` when valid, `ESP_ERR_INVALID_ARG` for bad pins, a unit out of range or a frequency the timer cannot make, `ESP_ERR_INVALID_STATE` when the unit is taken or for a moved-from object, or the driver error. |
| `write(speed)` | Speed in [-1, 1], clamped; a non-finite speed writes 0. A write with a nonzero compare value sets DIR (high for negative speed) at once, then the compare value, which takes effect at the next PWM period. A zero compare value, including a speed below one timer step, leaves DIR unchanged. No lock or allocation. |
| `forceLow()` | Holds the PWM output low regardless of `write()`. Idempotent register writes with no lock, allocation or log; callable from any task, concurrently with `write()`. |
| `releaseForce()` | Removes the force set by `forceLow()` or `start_forced`. Idempotent. It is not serialized against `forceLow()` on the same motor: the caller must keep a racing release from undoing a stop, as [`actuator.pwm_dir`](../../../components/mod_motor/README.md#actuatorpwm_dir) does with its stop epoch. |
| Destructor | Forces the output low before freeing the operator and timer. |

Calls on an invalid or moved-from object return `ESP_ERR_INVALID_STATE`.

## Resources

- Each `Motor` owns one MCPWM operator (six on the ESP32-S3) with one comparator and generator. An operator's two generators share a read-modify-write force register, so operators are never shared: one motor's release must not undo another's force.
- Each `Motor` also owns one MCPWM timer, so motors run at their own PWM frequencies. A group has three timers and three operators, so timers never run out first. All timers use one resolution: the timers of a group share its clock prescaler.
- The caller names the unit (D-87): the pool never picks one. Units 0..5 are owned slots, three per MCPWM group, so `unit / 3` is the group. IDF picks the operator and timer inside the group, so its operator index may differ from the unit; with three slots per group it always has one free.
- A FreeRTOS mutex guards the pool, and limits are enforced in the allocation path. A failed allocation releases what it took, in reverse order.

## Kconfig

"Motor HAL Configuration" in [Kconfig](Kconfig) sets `MOTOR_HAL_TIMER_RESOLUTION_HZ` (default 10 MHz). The PWM frequency is a setting of each motor: `pwm_freq_hz` of [`actuator.pwm_dir`](../../../../docs/protocol/types/actuator.pwm_dir.md).

A PWM period is `resolution / frequency` ticks, and duty has that many steps. At the default resolution:

| PWM frequency | Duty steps | Smallest duty |
|---|---|---|
| 5 kHz | 2000 | 0.05 % |
| 20 kHz | 500 | 0.2 % |
| 25 kHz (default) | 400 | 0.25 % |
| 50 kHz | 200 | 0.5 % |
| 100 kHz | 100 | 1 % |

A duty below one step writes zero. The step count is rounded to a whole number, so 33 kHz runs at 10 MHz / 303 = 33003 Hz.

## Rules

- It returns `esp_err_t` or `bool` and never reports through `diag`; the calling module reports.
- It has not run on a real motor yet; see [Deferred hardware checks](../../../../plans/hardware-checklist.md).
