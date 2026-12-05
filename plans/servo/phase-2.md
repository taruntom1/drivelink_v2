# Phase 2 — Pure Module Logic (`mod_servo`) & Native Tests

**Requirements covered**: `REQ-SCOPE-2` (pure logic), `REQ-SCOPE-3`, `REQ-MOD-2`,
`REQ-MOD-4`, `REQ-MATH-1..3`, `REQ-CFG-1..2`, `REQ-SAFE-1..3`, `REQ-ARM-1..2`,
`REQ-SLEW-1..2`, `REQ-SIG-1`, `REQ-TEST-2`.

---

## Goal

Implement the pure C++20/23 `actuator.servo_pwm` module and its hardware seam
(`mod_servo::hw::ServoOutput`), with zero ESP-IDF dependencies, and prove every
math, safety, slew, action, diagnostic, real-time, and concurrency behavior
through native unit tests under `firmware/test/native/`.

---

## Detailed Design

### 1. Pure component files under `firmware/components/mod_servo/`
- `include/mod_servo/modules.hpp`:
  - Declares `extern const core::ModuleType kServoPwmType;` in `namespace mod_servo`.
- `include/mod_servo/hardware.hpp`:
  - Declares `namespace mod_servo::hw`:
    - `class ServoOutput`:
      - `virtual ~ServoOutput() = default;` (forces output low and releases channel/timer).
      - `virtual core_os::Err writeDuty(uint32_t duty_ticks) = 0;` — writes 14-bit duty ticks and enables PWM output. Non-blocking, allocation-free, thread-safe with `stop()` (serialized per-channel by the backend).
      - `virtual core_os::Err stop() = 0;` — forces PWM output idle-low (stops pulses). Non-blocking, allocation-free, idempotent, callable from monitor concurrently with `writeDuty()`.
      - `virtual uint32_t resolutionBits() const = 0;` (returns `14`, or constant `kDutyResolutionBits = 14` in `hardware.hpp` so pulse->tick math is pure and shared cleanly).
    - `std::unique_ptr<ServoOutput> openServoPwm(uint8_t pwm_pin, uint16_t pwm_freq_hz, core_os::Err &err);`
      - Setup time only; created forced low (stopped). Returns `nullptr` and sets `err` on failure (`ESP_ERR_NOT_FOUND` on pool exhaustion).
- `src/servo_pwm.cpp`:
  - Pure `ServoPwm final : public core::Instance`.
  - **Does NOT** override `queryInterface()` for `kActuatorInterface` (returns `nullptr`).

### 2. Pure math & cross-param validation helpers
Keep the math deterministic, allocation-free, and directly testable:
- **Period & duty conversion**:
  - `constexpr uint32_t kDutyResolutionBits = 14;`
  - `constexpr uint32_t kMaxDutyTicks = (1U << kDutyResolutionBits) - 1U;` (`16383`)
  - `period_us = 1'000'000.0 / static_cast<double>(pwm_freq_hz)` (or float/uint64 integer math: `round(pulse_us * pwm_freq_hz * (1 << 14) / 1'000'000.0)` clamped to `[1, kMaxDutyTicks - 1]` — double/uint64 avoids float precision drift at 14-bit).
- **Cross-param validity (`checkConfig()`)**:
  - `min_pulse_us < max_pulse_us`
  - `static_cast<uint64_t>(max_pulse_us) * pwm_freq_hz < 1'000'000ULL` (strictly less than one PWM period, leaving a positive low interval)
  - `std::isfinite(min_angle) && std::isfinite(max_angle) && min_angle < max_angle`
  - `std::isfinite(limit_min) && std::isfinite(limit_max) && limit_min <= limit_max`
  - `limit_min >= min_angle && limit_max <= max_angle`
  - `std::isfinite(park_position)` (clamped into `[limit_min, limit_max]` when mapped)
- **Angle-to-pulse mapping (`angleToPulseUs(pos)`)**:
  1. `u = (pos + trim - min_angle) / (max_angle - min_angle)`
  2. `u = std::clamp(u, 0.0F, 1.0F)`
  3. If `invert`: `u = 1.0F - u`
  4. `pulse_us = min_pulse_us + u * (max_pulse_us - min_pulse_us)`
- **Precomputed park snapshot (atomics for `emergencyStop()`)**:
  - `std::atomic<bool> m_config_invalid{false};`
  - `std::atomic<bool> m_hold_park{false};`
  - `std::atomic<uint32_t> m_park_ticks{0};`
  - `recomputeConfig()` runs at end of `start()` and from the `OnChange` hook registered on all calibration/limit/park/invert/disarm_mode/trim params:
    - Evaluates `checkConfig()`.
    - Updates `ConfigInvalid` latched diagnostic (`raiseDiag` / `clearDiag` on transitions).
    - Computes clamped `park_pos = std::clamp(park_position, limit_min, limit_max)`, maps to `park_ticks`, stores `m_park_ticks` (release), `m_hold_park` (`disarm_mode == HoldPark`), `m_config_invalid`.
    - Note: because `Core::Loop::applyStaged()` copies every param in a batch BEFORE invoking hooks, `recomputeConfig()` sees the complete atomic batch.

### 3. State machine, receipts, slew & concurrency contract
- **Bindings in `start()`** (bind all params/signals/input BEFORE calling `hw::openServoPwm`):
  - `ctx.bindInput(d::kPositionSp, &m_position_sp, &m_position_receipt_us)`
  - If `m_pwm_pin == defs::kNoGpio`: `ctx.fail(kStartStagePin, -1); return false;`
  - Acquire `m_out = hw::openServoPwm(m_pwm_pin, m_pwm_freq_hz, err)`.
  - Run `recomputeConfig()`.
  - Apply initial disarmed output (`applyDisarmOutput()`): forced low if `stop_pwm` or `ConfigInvalid`; otherwise `writeDuty(park_ticks)`.
- **Stop-epoch & fault tracking** (same pattern as `actuator.pwm_dir`):
  - `std::atomic<bool> m_stopped{true};`
  - `std::atomic<uint32_t> m_stop_epoch{0};`
  - `std::atomic<bool> m_fault_raised{false};`
  - `std::atomic<bool> m_stop_failed{false};`
  - `applyEmergencyOutput()` (called from `emergencyStop()`, `onArmTransition(false)`, and fault handling):
    - `m_stop_epoch.fetch_add(1, seq_cst);`
    - `m_stopped.store(true, seq_cst);`
    - Decide hard-stop vs park: `const bool hard_stop = !m_hold_park.load(acquire) || m_config_invalid.load(acquire) || m_fault_raised.load(acquire);`
    - If `hard_stop`: `err = m_out->stop();`
    - Else: `err = m_out->writeDuty(m_park_ticks.load(acquire));`
      - If `writeDuty` fails, immediately fall back to `m_out->stop()` and mark `raiseFault()`!
    - Store `m_stop_failed = (err != core_os::kOk)`; if `err != kOk`, `raiseFault()`.
- **`onArmTransition(bool armed)`**:
  - `m_armed = armed;`
  - `m_boundary_us = 0;` (Core already reset `m_position_receipt_us = 0` before calling `onArmTransition`).
  - If `!armed`:
    - `m_waiting = false;`
    - `m_has_target = false;`
    - `applyEmergencyOutput();`
    - Update disarmed signals (`output_active`, `applied_position`, `applied_pulse_us`, `target_position`).
  - If `armed`:
    - `m_waiting = true;`
    - `m_has_target = false;`
    - Keep current disarmed output state (if `hold_park` and valid, `m_energized = true` and `m_applied_pos = clamped_park`; if `stop_pwm`, `m_energized = false`).
    - Open gate (`m_stopped.store(false, seq_cst)` guarded by `m_stop_epoch` check — if `m_stop_epoch` moved concurrently, re-apply `applyEmergencyOutput()`).
- **`tick(const core::TickContext &t)`**:
  - If `m_stopped.load(acquire)` (disarmed or stopped by monitor):
    - Enforce disarmed state (if `hold_park` and `!m_config_invalid` and `!m_fault_raised`, keep `park_position` updated if `trim` or `park_position` changed; else `stop()`), update fault clearing if write/stop succeeded, publish signals (`output_active`, `target_position`, `applied_position`, `applied_pulse_us`, `waiting_for_command = false`).
    - Return.
  - While armed and not stopped:
    - Check for fresh command: `if (m_position_receipt_us > m_boundary_us)` -> if `std::isfinite(m_position_sp)`:
      - `m_target_pos = std::clamp(m_position_sp, m_limit_min, m_limit_max);`
      - `m_waiting = false; m_has_target = true;`
      - `m_boundary_us = m_position_receipt_us;` (or track receipt so `release` only accepts strictly newer commands).
    - If `m_waiting`:
      - Maintain pre-command output (`hold_park` keeps driving `clamped_park` so live `trim` updates apply; `stop_pwm` keeps output stopped) and update signals.
    - Else (`m_has_target`):
      - Compute `next_pos`:
        - If `!m_energized || m_max_speed <= 0.0F`: `next_pos = m_target_pos` (snap on first command from unpowered or when slew disabled).
        - Else: `step = m_max_speed * t.dt_s`; move `m_applied_pos` toward `m_target_pos` by at most `step`.
      - Convert `next_pos` -> `pulse_us` -> `ticks`.
      - Read `epoch = m_stop_epoch.load(seq_cst)`, call `m_out->writeDuty(ticks)`.
      - If write failed: `raiseFault(); applyEmergencyOutput();` (forces low!).
      - Else if `m_stop_epoch.load(seq_cst) != epoch`: monitor raced during `writeDuty` -> `applyEmergencyOutput()` so the monitor stop wins!
      - Else: `m_energized = true; m_applied_pos = next_pos; m_applied_pulse_us = pulse_us; updateFault(false);`
    - Publish all 5 signals.
- **`runAction(uint16_t id, ...)`**:
  - Unknown ID -> `Status::fail(Result::InvalidArgument, Detail::UnknownRef)`.
  - If `!m_armed || m_stopped.load(acquire)` -> `Status::fail(Result::NotArmed, Detail::WrongState)`.
  - `kRelease`:
    - Stop PWM (`m_out->stop()`), on error `raiseFault(); applyEmergencyOutput(); return Status::fail(Result::Fault, Detail::None);`.
    - `m_energized = false; m_waiting = true; m_has_target = false;`
    - `m_boundary_us = m_position_receipt_us;` (require a strictly newer command or `park` to re-energize).
    - Update signals (`output_active = false`, `applied_position = NaN`, `applied_pulse_us = 0`, `target_position = NaN`, `waiting_for_command = true`).
  - `kPark`:
    - `m_target_pos = std::clamp(m_park_position, m_limit_min, m_limit_max);`
    - `m_waiting = false; m_has_target = true;`
    - `m_boundary_us = m_position_receipt_us;` (so an older `position_sp` does not override `park`, while a newer `position_sp` takes over smoothly).
    - Next tick drives/slews to `m_target_pos` (or applies immediately in `runAction`? Letting the next tick drive it keeps slew `dt_s` consistent and avoids double-writing in one tick).

### 4. Native tests under `firmware/test/native/`
- `firmware/test/native/tests/fake_servo_hw.cpp` (+ private header):
  - Simulates 8 channels and 4 ref-counted frequency timers (`ESP_ERR_NOT_FOUND` on 9th channel or 5th distinct frequency).
  - Fault injection hooks (`fail_next_write`, `fail_next_stop`, `on_write_callback` to inject a concurrent `emergencyStop()` mid-write for stop-epoch race testing!).
  - Records call counts, last ticks, stopped state, and destruction cleanup.
- `firmware/test/native/tests/test_servo_module.cpp`:
  - **Start & pool**: unset pin (`InitFailed` stage 1), driver error / 8-channel & 4-timer exhaustion (`InitFailed` stage 2), frequency timer sharing, destructor forces low & releases channel/timer, `controller.cascade_pid` rejects wiring to `actuator.servo_pwm`.
  - **Calibration & math**: `min/max_pulse_us`, `min/max_angle`, `limit_min/max`, `invert`, `trim` clamped inside `[min_pulse_us, max_pulse_us]`, 14-bit tick rounding at 50 Hz and 333 Hz, non-finite `position_sp` ignored.
  - **ConfigInvalid**: every invalid cross-param invariant raises `ConfigInvalid` (`blocks_arm`), forces PWM low even in `hold_park`, blocks `Core::arm()`, and clears automatically when fixed.
  - **Safety & ARM**: `stop_pwm` default forced low from creation; `hold_park` outputs park pulse while disarmed and on watchdog/stall `emergencyStop()`, forces low on `DriverFault`/`ConfigInvalid`/destruction; `onArmTransition(true)` clears stale receipts & holds `waiting_for_command = true`; `testgen` drives `position_sp` and hands off cleanly.
  - **Slew-rate**: `max_speed == 0` immediate; `max_speed > 0` multi-tick ramp; snap on first command out of `stop_pwm`; smooth slew from `park_position` out of `hold_park`.
  - **Actions**: `release` and `park` refused while disarmed (`NotArmed`); `release` cuts PWM & re-enters `waiting_for_command` until newer `position_sp` or `park`; `park` drives/slews to `park_position` without stale `position_sp` overriding it.
  - **Concurrency & RT guard**: mid-write `emergencyStop()` race (stop-epoch wins); `DriverFault` raise/force-low/recovery + `ACK_FAULT`; `core_os::RealtimeGuard` verifies zero heap allocations in `tick()`, `onArmTransition()`, `emergencyStop()`, and `runAction()`.
- Update `firmware/test/native/CMakeLists.txt` to include `mod_servo/src/servo_pwm.cpp`, `mod_servo/include`, `tests/fake_servo_hw.cpp`, and `tests/test_servo_module.cpp`.

---

## Exit Gate

- [ ] `python tools/validate.py --only gen native` passes with zero warnings (`-Werror`).
- [ ] All native servo tests pass under the real-time allocation guard.
- [ ] Update [status.md](status.md) Phase 2 -> `in review`, and open PR `servo_module-phase-2` -> `servo_module`.
