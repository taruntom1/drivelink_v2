# Phase 4 — `vdev` Simulated Backend & Host/CLI Smoke Test

**Requirements covered**: `REQ-SCOPE-4`, `REQ-SCOPE-5` (script), `REQ-TEST-3`.

---

## Goal

Expose the real `actuator.servo_pwm` module inside `drivelink-vdev` using a
simulated 8-channel / 4-timer LEDC backend, and add `host/test/servo_smoke.py`
to validate end-to-end discovery, configuration, persistence, arming, command
groups, `testgen`, `release`/`park` actions, slew-rate limiting, `hold_park`,
and watchdog disarm through the CLI.

---

## Detailed Changes

### 1. Simulated LEDC backend in `host/vdev/`
- `host/vdev/src/servo_hw_sim.cpp`:
  - Implements `mod_servo::hw::openServoPwm()` with a mutex-guarded simulated
    pool mirroring ESP32-S3 limits:
    - 8 channels max (`-1` / `ESP_ERR_NOT_FOUND`-equivalent non-zero error when
      exhausted).
    - 4 ref-counted frequency timers (channels sharing `pwm_freq_hz` share a
      timer; 5th distinct frequency returns pool-exhausted error).
  - `SimServoOutput` uses atomic state (`std::atomic<bool> stopped`,
    `std::atomic<uint32_t> duty_ticks`) so concurrent monitor `emergencyStop()`
    and loop `tick()` are race-free under ThreadSanitizer (`DRIVELINK_TSAN`) and
    real-time allocation guard (`--wrap=malloc`).
- `host/vdev/CMakeLists.txt`:
  - Add `${COMPONENTS}/mod_servo/src/servo_pwm.cpp` to `drivelink_native_core`
    (or `drivelink-vdev`) and `${COMPONENTS}/mod_servo/include` to include dirs.
  - Add `src/servo_hw_sim.cpp` to `drivelink-vdev` (keeping `host_tests` clean
    if `host_tests` links `drivelink_native_core` without `servo_hw_sim.cpp` —
    either put `servo_pwm.cpp` + `servo_hw_sim.cpp` on `drivelink-vdev` or link
    `servo_hw_sim.cpp` into `drivelink_native_core` so `host_tests` never has
    an unresolved `openServoPwm` symbol!).
- `host/vdev/src/main.cpp`:
  - `#include "mod_servo/modules.hpp"`
  - Add `&mod_servo::kServoPwmType` to the registered module types array.
- Check existing host tests (`host/test/test_discovery.cpp`,
  `host/test/cli_golden.py`, `host/test/integration.py`) for any hardcoded type
  counts or golden output snapshots impacted by `vdev` advertising
  `actuator.servo_pwm`, and update them cleanly if needed.

### 2. Host & bench smoke script: `host/test/servo_smoke.py`
Model after `host/test/motor_smoke.py` and `host/test/imu_smoke.py`:
- CLI options:
  - `--cli <path>`, `--endpoint <serial://... or tcp://...>` or `--vdev <path>`
  - `--modules vdev|real` (plus `--no-servo` for bare-board without a physical
    servo attached, `--confirm-first-run` required before driving a real pin
    with a servo attached)
  - `--pwm-pin P`, `--pwm-freq F` (default `50`), `--min-us`, `--max-us`,
    `--pool-check` (optional test creating 8 instances + 9th failing with
    `InitFailed` stage 2, and 5 distinct frequencies failing on 5th)
- Test sequence (restores original layout & settings on exit):
  1. **Discovery**: Verify `actuator.servo_pwm` (`0x23`) descriptor, all params,
     signals, `position_sp` input, `release`/`park` actions, and diag codes.
  2. **Unset-pin failure**: Add instance without `pwm_pin`, save/reboot ->
     verify `InitFailed` stage 1 and ARM refused.
  3. **Basic `stop_pwm` + `waiting_for_command`**: Configure valid `pwm_pin`,
     save/reboot -> disarmed `output_active == false`, `applied_pulse_us == 0`,
     `applied_position == NaN`. Configure command/sub groups, ARM ->
     `waiting_for_command == true`, still `output_active == false`.
  4. **Commanding, calibration, soft limits & live `trim`**: Send `position_sp`
     (center, min/max, out-of-range clamped to `limit_min`/`limit_max`), verify
     `target_position`, `applied_position`, `applied_pulse_us`, `output_active == true`.
     Adjust live `trim` and verify pulse shifts while clamped to `[min_pulse_us, max_pulse_us]`.
  5. **Slew-rate (`max_speed`)**: Set `max_speed > 0`, step `position_sp`, verify
     monotonic intermediate `applied_position` samples converging to target.
  6. **Actions (`release` & `park`)**: Run `release` -> `output_active == false`,
     `waiting_for_command == true`; run `park` -> drives to `park_position`,
     `output_active == true`, `waiting_for_command == false`. Verify both
     actions return `NotArmed` after DISARM.
  7. **`testgen` handoff**: Run short `testgen` step on `position_sp`, verify
     response and clean stop.
  8. **Watchdog & `hold_park`**: Let watchdog expire in `stop_pwm` ->
     `output_active == false`. Switch to `disarm_mode = hold_park` with non-zero
     `park_position`, verify disarmed `output_active == true` at `park_position`,
     ARM -> verify smooth slew from `park_position` on first command, let
     watchdog expire -> returns to `park_position`.
  9. **`ConfigInvalid` interlock**: While disarmed, set `min_pulse_us > max_pulse_us`
     -> verify `ConfigInvalid` raised, `output_active == false` (even in
     `hold_park`), ARM refused; restore valid range -> `ConfigInvalid` clears.
  10. **Pool exhaustion (`--pool-check`)**: Verify 8 channels succeed, 9th fails
      (`InitFailed` stage 2); verify 4 distinct frequencies succeed, 5th fails.
  11. **Cleanup**: Restore original saved layout/settings and reboot.

### 3. Register in host integration suite
- Wire `servo_smoke.py` into `host/test/integration.py` (or as a CTest entry in
  `host/test/CMakeLists.txt` matching `host-identity` / `host-integration`) so
  `python tools/validate.py quick` and CI run it automatically on every PR.

---

## Exit Gate

- [ ] `drivelink-vdev` builds with zero warnings and exposes `actuator.servo_pwm`.
- [ ] `host/test/servo_smoke.py` passes cleanly against `vdev` (including `--pool-check`).
- [ ] `python tools/validate.py quick` passes completely (generator, native tests, host unit & integration tests).
- [ ] Update [status.md](status.md) Phase 4 -> `in review`, and open PR `servo_module-phase-4` -> `servo_module`.
