# Servo Module (`actuator.servo_pwm`) — Requirements

This document captures the agreed requirements for the DriveLink RC PWM servo
actuator module (`actuator.servo_pwm`). Implementation architecture and phased
delivery plans live alongside this file in `plans/servo/`.

---

## 1. Purpose & Scope

### 1.1 Hardware target
- **REQ-HW-1**: Support standard positional RC PWM servos driven directly from
  ESP32-S3 GPIO pins (analog and digital servos accepting `50–333 Hz` pulse
  trains, configurable pulse widths within `300–2700 µs`).
- **REQ-HW-2**: Out of scope for v1: continuous-rotation servos, I2C PWM
  expanders (PCA9685), and smart serial bus servos (UART half-duplex).

### 1.2 ESP32-S3 peripheral & resource pooling
- **REQ-PERIPH-1**: Use the ESP32-S3 **LEDC** peripheral (currently unused by
  other DriveLink modules) so servos never contend with `actuator.pwm_dir` DC
  motors on MCPWM.
- **REQ-PERIPH-2**: Use **14-bit LEDC timer resolution** across the full
  `50–333 Hz` frequency range (~1.22 µs/step at 50 Hz, ~0.18 µs/step at 333 Hz).
- **REQ-PERIPH-3**: Follow the **one module instance per servo** model. Up to
  **8 servo instances** may run concurrently (the 8 ESP32-S3 LEDC channels),
  sharing up to **4 LEDC timers** via reference-counted allocation keyed by
  `pwm_freq_hz` (supporting up to 4 distinct PWM frequencies simultaneously).
- **REQ-PERIPH-4**: Allocate hardware resources (GPIO pin + LEDC channel/timer)
  only in `start()`, after binding all items and validating pin presence.
  Release the LEDC channel and decrement/free its timer in the destructor.
  Ensure the output is forced low before releasing hardware on destruction.

### 1.3 Repository deliverables
- **REQ-SCOPE-1**: Protocol definitions (`protocol/defs/actuator.servo_pwm.yaml`
  and `protocol/defs/diag_codes.yaml`) plus regenerated headers and docs via
  `python tools/gen/gen.py`.
- **REQ-SCOPE-2**: Firmware components: a dedicated LEDC servo HAL
  (`firmware/components/servo_hal/`) and servo module
  (`firmware/components/mod_servo/`), registered in `firmware/main/main.cpp`.
  No changes required in `libdrivelink`, CLI, agent, or generic GUI/ROS views.
- **REQ-SCOPE-3**: Pure-logic native unit tests under `firmware/test/native/`
  exercising the module against a fake backend under the native real-time guard.
- **REQ-SCOPE-4**: Virtual device (`host/vdev/`) integration with a fake LEDC
  backend plus host/CLI smoke testing (`host/test/`) so full end-to-end
  CLI/GUI/agent workflows can be exercised without physical hardware.
- **REQ-SCOPE-5**: Bench hardware smoke script (supporting `--mock` / `vdev` and
  `--modules real`) and a deferred hardware verification entry in
  `plans/hardware-checklist.md`.

---

## 2. DriveLink Module Identity & Loop Placement

- **REQ-MOD-1**: Module type name: `actuator.servo_pwm`, `type_id: 0x23` (in the
  `0x2x` motion/actuator block; unused).
- **REQ-MOD-2**: Standalone directly-commanded actuator in the `actuator.*`
  category:
  - Automatically registered in `Core::m_actuators` to receive `emergencyStop()`
    from the core safety monitor, fast-path DISARM, watchdog timeout, loop
    stall, and `Core::stop()` without changing core safety rules.
  - Does **not** expose `mod_motor::kActuatorInterface`, so accidentally wiring
    `controller.cascade_pid` to `actuator.servo_pwm` fails cleanly at startup.
- **REQ-MOD-3**: Loop class: `realtime: any` — may run in either a real-time
  loop or a non-real-time loop.
- **REQ-MOD-4**: Real-time discipline: `tick()`, `onArmTransition()`,
  `emergencyStop()`, and `runAction()` must be strictly real-time safe (no heap
  allocation, no blocking, no logging, bounded O(1) work).

---

## 3. Wire Interface (`actuator.servo_pwm`)

All angular values use SI **radians (`rad`)**, angular rates use **`rad/s`**,
frequencies use **`Hz`**, and pulse widths use microseconds (**`us`**).

### 3.1 Parameters

| Parameter | Type | Unit | Range | Default | Flags / Mutability | Description |
|---|---|---|---|---|---|---|
| `pwm_pin` | `u8` | — | GPIO policy | `0xFF` | `reboot_required`, `gpio: true` | Servo PWM output pin. |
| `pwm_freq_hz` | `u16` | `Hz` | `50..333` | `50` | `reboot_required` | LEDC PWM refresh frequency. |
| `min_pulse_us` | `u16` | `us` | `300..2700` | `1000` | `locked_while_armed` | Calibrated minimum pulse width (conservative default to avoid jamming end-stops). |
| `max_pulse_us` | `u16` | `us` | `300..2700` | `2000` | `locked_while_armed` | Calibrated maximum pulse width. |
| `min_angle` | `f32` | `rad` | `-2π..2π` | `-π/2` | `locked_while_armed` | Angle corresponding to `min_pulse_us` (before `invert`). |
| `max_angle` | `f32` | `rad` | `-2π..2π` | `+π/2` | `locked_while_armed` | Angle corresponding to `max_pulse_us` (before `invert`). |
| `limit_min` | `f32` | `rad` | `-2π..2π` | `-π/2` | `locked_while_armed` | Lower soft travel limit applied to commanded positions. |
| `limit_max` | `f32` | `rad` | `-2π..2π` | `+π/2` | `locked_while_armed` | Upper soft travel limit applied to commanded positions. |
| `invert` | `bool` | — | — | `false` | `locked_while_armed` | Reverse servo direction across the calibrated range. |
| `disarm_mode` | `enum` | — | `stop_pwm=0`, `hold_park=1` | `stop_pwm` | `locked_while_armed` | Output behavior while disarmed and on `emergencyStop()`. |
| `park_position` | `f32` | `rad` | `-2π..2π` | `0.0` | `locked_while_armed` | Safe/park angle used by `hold_park` and the `park` action. |
| `trim` | `f32` | `rad` | `-0.5..0.5` | `0.0` | Live | Mechanical horn offset applied before mapping to pulse width; final pulse is always clamped to `[min_pulse_us, max_pulse_us]`. |
| `max_speed` | `f32` | `rad/s` | `0..100` | `0.0` | Live | Optional slew-rate limit (`0` = unlimited / immediate pass-through). |

- **REQ-PARAM-1**: Strict mutability policy — only `trim` and `max_speed` are
  live-editable while armed. Hardware settings (`pwm_pin`, `pwm_freq_hz`) are
  `reboot_required`; all calibration, soft-limit, inversion, and disarm/park
  settings are `locked_while_armed`.

### 3.2 Input

| Input | Type | Unit | Range | Flags | Description |
|---|---|---|---|---|---|
| `position_sp` | `f32` | `rad` | `-2π..2π` | `testgen: true` | Target servo angle. |

### 3.3 Signals

| Signal | Type | Unit | Description |
|---|---|---|---|
| `target_position` | `f32` | `rad` | Clamped target position after soft limits (`0.0` when inactive/waiting; see §4.5). |
| `applied_position` | `f32` | `rad` | Position currently being output after slew limiting (`park_position` when holding park; `0.0` when pulses are stopped). |
| `applied_pulse_us` | `f32` | `us` | Pulse width written to the LEDC driver (`0.0` when pulses are stopped). |
| `output_active` | `bool` | — | `true` when PWM pulses are actively driven; `false` when forced low / stopped. |
| `waiting_for_command` | `bool` | — | `true` while armed and waiting for a fresh `position_sp` command (or `park` action). |

### 3.4 Actions (`runs_in: loop`)

| Action | Args / Results | Description |
|---|---|---|
| `release` | none | While armed, stops PWM pulses on this servo (`output_active = false`) and enters `waiting_for_command = true` until a fresh `position_sp` command (or `park`) arrives. Refused with `Result::NotArmed` while disarmed. |
| `park` | none | While armed, clears `waiting_for_command` and sets the active target to `park_position` (slewing if `max_speed > 0` and already energized, or snapping if unpowered). Refused with `Result::NotArmed` while disarmed. |

---

## 4. Functional & Safety Behavior

### 4.1 Calibration, soft limits & pulse mapping
- **REQ-MATH-1**: Compute the effective allowed angle interval as the
  intersection of calibrated and soft limits (enforced by cross-param
  validation so `min_angle <= limit_min <= limit_max <= max_angle`). Clamp all
  commanded targets (`position_sp` and `park_position`) into
  `[limit_min, limit_max]`. Non-finite `position_sp` values are ignored/rejected
  without disturbing the current output.
- **REQ-MATH-2**: Linear angle-to-pulse mapping:
  1. Apply `trim` to the slew-limited angle `pos` (after soft clamping):
     `u = (pos + trim - min_angle) / (max_angle - min_angle)`.
  2. Clamp `u` to `[0, 1]` so `trim` can never overdrive `[min_pulse_us, max_pulse_us]`.
  3. If `invert` is `true`, replace `u` with `1 - u`.
  4. `pulse_us = min_pulse_us + u * (max_pulse_us - min_pulse_us)`.
- **REQ-MATH-3**: Convert `pulse_us` to 14-bit LEDC duty ticks cleanly using
  the configured `pwm_freq_hz`, rounding to the nearest tick and clamping below
  100% duty (`(1 << 14) - 1`).

### 4.2 Cross-parameter validation (`ConfigInvalid`)
- **REQ-CFG-1**: Validate cross-parameter invariants at `start()` and whenever
  any `locked_while_armed` calibration/limit/park parameter changes:
  - `min_pulse_us < max_pulse_us`
  - `max_pulse_us < period_us` (where `period_us = 1_000_000 / pwm_freq_hz`,
    leaving a positive low margin so the signal never degenerates to constant high)
  - `min_angle < max_angle`
  - `limit_min <= limit_max`
  - `limit_min >= min_angle` and `limit_max <= max_angle`
  - `park_position` is finite (clamped into `[limit_min, limit_max]` when used,
    or validated within `[limit_min, limit_max]`)
- **REQ-CFG-2**: Whenever any cross-parameter check fails:
  - Raise latched diagnostic `actuator_servo_pwm.ConfigInvalid` (`blocks_arm: true`).
  - Force the PWM output **low** (even when `disarm_mode == hold_park`).
  - Clear `ConfigInvalid` automatically as soon as the parameter combination
    becomes valid again.

### 4.3 Disarmed & `emergencyStop()` behavior
- **REQ-SAFE-1**: When `disarm_mode == stop_pwm` (the default):
  - Output is forced low (no PWM pulses) from hardware creation in `start()`,
    while disarmed, and on every `emergencyStop()` (DISARM, watchdog timeout,
    loop stall, fault, shutdown).
- **REQ-SAFE-2**: When `disarm_mode == hold_park`:
  - While disarmed (including after `start()` once config is valid) and on
    normal `emergencyStop()` (DISARM, watchdog timeout, loop stall), output
    holds the precomputed `park_position` pulse.
  - On **`DriverFault`**, **`ConfigInvalid`**, or **instance destruction**
    (shutdown), PWM is always forced low regardless of `disarm_mode`.
- **REQ-SAFE-3**: Concurrency contract — `emergencyStop()` may run on the
  monitor task concurrently with `tick()` and `onArmTransition()` on the owning
  loop. Use an atomic stop-epoch + atomic precomputed park duty (and
  thread-safe/nonblocking HAL stop/park primitives) so a racing ARM release or
  tick can never undo a monitor stop.

### 4.4 ARM transition & `waiting_for_command`
- **REQ-ARM-1**: On `onArmTransition(true)`:
  - Clear stale pre-ARM command receipts so pre-ARM values never fire on ARM.
  - Set `waiting_for_command = true`.
  - Retain the current disarmed output state (`stop_pwm` stays unpowered/low;
    `hold_park` keeps outputting `park_position`) until a fresh `position_sp`
    command (via command group or `testgen`) or the `park` action arrives.
- **REQ-ARM-2**: On `onArmTransition(false)` (DISARM):
  - Clear `waiting_for_command` (`false`) and enforce the configured
    `disarm_mode` (or force low on fault/invalid config).

### 4.5 Motion shaping (slew-rate limiting) & signals
- **REQ-SLEW-1**: When `max_speed == 0`, the active target passes straight
  through to `applied_position` on the same tick.
- **REQ-SLEW-2**: When `max_speed > 0`:
  - Step `applied_position` toward `target_position` by at most
    `max_speed * dt_s` per tick (using `TickContext::dt_us`).
  - When energizing from an unpowered state (`output_active == false`, e.g.,
    first command after `stop_pwm` or after `release`), snap `applied_position`
    directly to `target_position` on that first tick (physical position is
    unknown while unpowered), then slew smoothly on subsequent target changes.
  - When already energized (e.g., transitioning out of `hold_park` at
    `park_position`), slew smoothly from the current `applied_position` to the
    new `target_position`.
- **REQ-SIG-1**: Signal conventions (all wire `f32` signals remain finite per
  `libdrivelink` decoding rules; `output_active` and `waiting_for_command`
  indicate active/waiting state):
  - When `output_active == false`: `applied_position = 0.0`,
    `applied_pulse_us = 0.0`.
  - When `output_active == true`: `applied_position` and `applied_pulse_us`
    reflect the angle and microsecond pulse width written on that tick.
  - `target_position` reflects the clamped active target (`park_position` while
    holding park, `0.0` when disarmed in `stop_pwm` or armed and
    `waiting_for_command` with no active output).

---

## 5. Diagnostics (`source: actuator_servo_pwm`)

| Code | Name | Severity | Kind | Flags | Description |
|---|---|---|---|---|---|
| `1` | `InitFailed` | `error` | `record` | — | Instance failed to start. `arg0`: stage `1` = `pwm_pin` unset (`0xFF`), stage `2` = LEDC allocation/setup failed (`esp_err = ESP_ERR_NOT_FOUND` when all 8 channels or 4 frequency timers are in use); core stages `0x100..0x103` keep their standard meaning. |
| `2` | `DriverFault` | `error` | `latched` | `disarms: true` | An LEDC write or stop call failed; output is forced low. Clears on the next tick whose write and last stop both succeeded; `ACK_FAULT` is still required. |
| `3` | `ConfigInvalid` | `warning` | `latched` | `blocks_arm: true` | Cross-parameter calibration/limit check failed; output is forced low (even in `hold_park`) and ARM is blocked until parameters are corrected. Clears automatically when valid. |

---

## 6. Verification & Acceptance Criteria

- **REQ-TEST-1**: `python tools/validate.py --only gen native fw fw-nolog`
  passes with zero warnings.
- **REQ-TEST-2**: Native tests under `firmware/test/native/` cover:
  - Start stages (pin unset, pool exhaustion for channels and timers, timer
    sharing by frequency, bind-before-hardware order, destructor release).
  - Calibration math (linear mapping, `invert`, `trim` clamping inside pulse
    bounds, soft limits, non-finite inputs, `ConfigInvalid` raise/clear).
  - Safety state machine (`stop_pwm` and `hold_park`, ARM `waiting_for_command`
    with stale receipt clearing, `testgen` handoff, `release` and `park`
    actions armed vs disarmed, `DriverFault` raise/force-low/clear, concurrent
    `emergencyStop()` stop-epoch races).
  - Slew-rate limiting (`max_speed == 0` pass-through, `max_speed > 0`
    ramping, snap from unpowered vs slew from `hold_park`).
  - Real-time guard (zero heap allocations and zero forbidden calls in `tick()`,
    `onArmTransition()`, `emergencyStop()`, `runAction()`).
- **REQ-TEST-3**: Host/vdev smoke script exercises `actuator.servo_pwm` end-to-end
  through CLI on `vdev` (layout add/configure/save/reload, ARM, command groups,
  signals, `release`/`park` actions, watchdog disarm, `hold_park`).
- **REQ-TEST-4**: Bare-board / physical servo checks are documented in
  `plans/hardware-checklist.md` (pool check, PWM frequency & pulse-width scope
  check, live servo sweep, watchdog/stall `stop_pwm` and `hold_park` checks).
