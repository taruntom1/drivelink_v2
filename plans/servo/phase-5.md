# Phase 5 — Hardware Checklist, Bare-Board Verification & Final Validation

**Requirements covered**: `REQ-SCOPE-5`, `REQ-TEST-1`, `REQ-TEST-4`,
repository PR & bench rules (`AGENTS.md`, `docs/bench.md`,
`docs/adding-a-module.md`).

---

## Goal

Record deferred physical-servo & oscilloscope checks in
`plans/hardware-checklist.md`, run all applicable bare-board checks on the
ESP32-S3 (when connected), measure loop tick timing and task stack high-water
marks, log results in `plans/hardware-log.md`, and run full validation before PR.

---

## Detailed Changes

### 1. Update `plans/hardware-checklist.md`
Add a new `## Servo (LEDC PWM)` section with deferred checks matching the
format of existing motor/IMU checks:

1. **Servo bare-board & pool check (`S5-1`)**:
   - **Run**: `python host/test/servo_smoke.py --cli <cli> --endpoint serial://COM3 --modules real --no-servo --pwm-pin P --pool-check` (normal firmware).
   - **Needs**: Bare ESP32-S3 board (no servo required).
   - **Verify**: Add/configure/save/reload, unset-pin `InitFailed` stage 1 & ARM refusal, 8-channel / 4-timer LEDC pool exhaustion (`InitFailed` stage 2), `ConfigInvalid`, `stop_pwm`/`hold_park`, `release`/`park` actions, watchdog disarm, zero overruns, stack marks > 1 KB, layout restored.
   - **Pass**: All smoke assertions pass, zero loop overruns, longest tick within budget, all task stack marks > 1 KB.

2. **Servo PWM frequency & pulse-width scope check (`S5-2`)**:
   - **Run**: `python host/test/servo_smoke.py --cli <cli> --endpoint serial://COM3 --modules real --no-servo --pwm-pin P --pwm-freq F` at `F = 50, 100, 333 Hz` with an oscilloscope or logic analyzer on pin `P`.
   - **Needs**: Bare ESP32-S3 board + oscilloscope / logic analyzer.
   - **Verify**: Measure frequency accuracy, pulse width at `min_angle`, `0`, `max_angle`, `trim`, `invert`, clean low idle level in `stop_pwm` / after `release` / on `DriverFault` / on `ConfigInvalid`, and clean resumption of pulses on next command after `ledc_stop`.
   - **Pass**: Measured frequency within 1% of target, pulse widths within ±3 µs of `applied_pulse_us` (14-bit quantization + clock tolerance), idle output stays cleanly low (0 V) with zero glitches on disarm/release/resume.

3. **Physical servo bring-up, slew & failsafe (`S5-3`)**:
   - **Run**: `python host/test/servo_smoke.py --cli <cli> --endpoint serial://COM3 --modules real --confirm-first-run --pwm-pin P --min-us 1000 --max-us 2000` (with servo on an external 5V current-limited supply sharing GND with ESP32-S3, horn unobstructed).
   - **Needs**: RC PWM servo + external 5V supply.
   - **Verify**: Confirm horn stays limp before ARM and on ARM before first command; moves smoothly to center, limits, and under `max_speed` slew; `release` de-energizes horn; `park` moves to `park_position`; watchdog timeout stops pulses in `stop_pwm` and holds `park_position` in `hold_park`.
   - **Pass**: Smooth, glitch-free mechanical motion matching polarity and limits; safe failsafe behavior verified in both `stop_pwm` and `hold_park`.

### 2. Bare-board bench execution (when ESP32-S3 is connected)
Follow `docs/bench.md` strictly (ask before driving output pins; restore saved
layout and normal firmware afterwards):
- Flash normal firmware (`python tools/bench_fw.py normal`).
- Run bare-board smoke check (`S5-1`, `--no-servo --pool-check`).
- Capture loop `max_run_us` (longest tick) and task stack high-water marks
  (must remain > 1 KB).
- Restore original saved layout/settings.
- Log actual results in `plans/hardware-log.md` (if no board is attached, note
  the blocker and keep `S5-1..S5-3` pending in `plans/hardware-checklist.md`
  per `AGENTS.md`).

### 3. Full pre-PR validation
- Run `python tools/validate.py full` (or all checks for touched areas: `gen`,
  `native`, `fw`, `fw-nolog`, host unit/integration, and `tools/version.py --check`).
- Verify zero warnings across all builds.

---

## Exit Gate

- [ ] `plans/hardware-checklist.md` updated with `S5-1`, `S5-2`, `S5-3`.
- [ ] Bare-board check (`S5-1`) executed and logged in `plans/hardware-log.md` (or explicitly deferred if no board is connected).
- [ ] `python tools/validate.py full` passes with zero warnings.
- [ ] Update [status.md](status.md) Phase 5 -> `in review` / `merged`, merge `servo_module-phase-5` PR into `servo_module`, and open the final PR from `servo_module` into `main`.
