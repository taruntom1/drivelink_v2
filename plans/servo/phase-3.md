# Phase 3 — ESP32-S3 LEDC HAL (`servo_hal`), IDF Backend & Firmware Integration

**Requirements covered**: `REQ-HW-1`, `REQ-PERIPH-1..4`, `REQ-SCOPE-2`,
`REQ-SAFE-3`, `REQ-TEST-1`.

---

## Goal

Implement the ESP32-S3 LEDC hardware abstraction (`servo_hal`), wire
`mod_servo` to it through `src/idf/servo_hw_idf.cpp`, register
`actuator.servo_pwm` in `firmware/main/main.cpp`, write component READMEs, and
verify zero-warning normal and no-console ESP-IDF builds.

---

## Detailed Changes

### 1. New component: `firmware/components/servo_hal/`
Mirror `firmware/components/motor_hal/`:
- `CMakeLists.txt`:
  - `SRCS "src/esp_servo.cpp" "src/ledc_pool.cpp"`
  - `INCLUDE_DIRS "include"`
  - `PRIV_INCLUDE_DIRS "priv_include"`
  - `REQUIRES esp_driver_ledc esp_driver_gpio`
- `priv_include/ledc_pool.hpp` & `src/ledc_pool.cpp`:
  - Static FreeRTOS mutex guarding setup/teardown allocation (never taken on RT paths).
  - **Channel pool**: 8 slots (`LEDC_CHANNEL_0..LEDC_CHANNEL_7` in `LEDC_LOW_SPEED_MODE`, the sole speed mode on ESP32-S3).
  - **Timer pool**: 4 slots (`LEDC_TIMER_0..LEDC_TIMER_3`), each tracking `{bool in_use, uint16_t freq_hz, uint8_t ref_count}`:
    - On `allocate(pwm_gpio, pwm_freq_hz, out)`:
      1. Validate `pwm_gpio` and `pwm_freq_hz` (`50..333`).
      2. Find a free LEDC channel; if none, return `ESP_ERR_NOT_FOUND`.
      3. Find an active timer with `freq_hz == pwm_freq_hz` (increment `ref_count`); otherwise find a free timer, configure it with `ledc_timer_config()` (`LEDC_TIMER_14_BIT`, `LEDC_AUTO_CLK`, `freq_hz`), and set `ref_count = 1`. If no free timer, return `ESP_ERR_NOT_FOUND`.
      4. Configure channel via `ledc_channel_config()` with `duty = 0`, `hpoint = 0`, `gpio_num = pwm_gpio`, `timer_sel = timer`.
      5. Immediately call `ledc_stop(LEDC_LOW_SPEED_MODE, channel, 0)` so the output starts forced low.
      6. On any failure, roll back timer `ref_count` (calling `ledc_timer_config` with `deconfigure = true` if last ref) and channel reservation cleanly.
    - On `deallocate(ch)`:
      1. Force output low (`ledc_stop(LEDC_LOW_SPEED_MODE, ch.channel, 0)`).
      2. Reset GPIO to safe input/low or disconnect LEDC signal (`gpio_reset_pin` or leave idle low — match `motor_hal` behavior cleanly and document it in `README.md`).
      3. Free channel slot; decrement timer `ref_count`, and when `0`, deconfigure timer (`deconfigure = true`) and free timer slot.
- `include/esp_servo.hpp` & `src/esp_servo.cpp`:
  - Move-only `servo_hal::Servo` class (no `diag` logging; returns `esp_err_t`).
  - Per-channel `portMUX_TYPE m_mux = portMUX_INITIALIZER_UNLOCKED;` spinlock:
    - `esp_err_t writeDuty(uint32_t duty_ticks)`:
      - Clamps/validates `duty_ticks <= ((1U << 14) - 1U)`.
      - Inside `portENTER_CRITICAL(&m_mux)` / `portEXIT_CRITICAL(&m_mux)`: calls `ledc_set_duty()` + `ledc_update_duty()`.
      - Verify against ESP-IDF 5.5 `driver/ledc.h` / `ledc.c` that `ledc_set_duty` + `ledc_update_duty` re-enables output after `ledc_stop` without needing `ledc_channel_config`, and that calling them inside a spinlock has no blocking calls (IDF's `ledc` driver uses `portENTER_CRITICAL` internally, so verify nested critical section behavior or release `m_mux` / avoid nested spinlock issues if IDF's `ledc_set_duty` logs on error — specifically validate inputs BEFORE entering `m_mux` so IDF never hits `ESP_LOGE` inside the critical section!).
    - `esp_err_t stop()`:
      - Inside `portENTER_CRITICAL(&m_mux)`: calls `ledc_stop(LEDC_LOW_SPEED_MODE, ch, 0)`.
    - `~Servo()`: calls `stop()` then `LedcPool::deallocate()`.
- `README.md`:
  - Documents API contract, 8-channel / 4-timer resource pool, 14-bit resolution table (50 Hz..333 Hz step sizes), dual-core spinlock contract, and rules (no `diag`, `ESP_ERROR_CHECK` forbidden).

### 2. IDF backend & build file for `firmware/components/mod_servo/`
- `src/idf/servo_hw_idf.cpp`:
  - Implements `mod_servo::hw::openServoPwm()` wrapping `servo_hal::Servo` in a `ServoOutput` adapter.
- `CMakeLists.txt`:
  - `idf_component_register(SRCS "src/servo_pwm.cpp" "src/idf/servo_hw_idf.cpp" INCLUDE_DIRS "include" REQUIRES core core_os protocol PRIV_REQUIRES servo_hal)`
- `README.md`:
  - Documents `actuator.servo_pwm` purpose, calibration math, soft limits, `disarm_mode` (`stop_pwm` vs `hold_park`), `waiting_for_command`, `release`/`park` actions, diagnostics, and link to generated `docs/protocol/types/actuator.servo_pwm.md`.

### 3. Firmware registration & RAM estimate check
- `firmware/main/CMakeLists.txt`: add `mod_servo` to `REQUIRES`.
- `firmware/main/main.cpp`:
  - `#include "mod_servo/modules.hpp"`
  - Add `&mod_servo::kServoPwmType` to `kModuleTypes` (array size `8` -> `9`).
- Check `sizeof(ServoPwm)` + `servo_hal::Servo` heap allocation against `core::kModuleRamBytes` (`1536` bytes in `firmware/components/core/include/core/ram_estimate.hpp`). Expected usage is < 300 bytes, well inside `kModuleRamBytes` (no increase expected; verify with `static_assert` or build check).

---

## Exit Gate

- [ ] `python tools/validate.py --only gen native fw fw-nolog` passes with zero warnings (both normal and no-console builds).
- [ ] Confirmed in ESP-IDF 5.5 `ledc.c` that `ledc_set_duty` + `ledc_update_duty` cleanly resumes pulses after `ledc_stop` and does not block or log on valid arguments inside the per-channel critical section.
- [ ] `servo_hal/README.md` and `mod_servo/README.md` are complete and accurate.
- [ ] Update [status.md](status.md) Phase 3 -> `in review`, and open PR `servo_module-phase-3` -> `servo_module`.
