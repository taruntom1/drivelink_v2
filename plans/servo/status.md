# Servo Module (`actuator.servo_pwm`) — Status & Plan Overview

Track the 5-phase implementation of `actuator.servo_pwm` against
[requirements.md](requirements.md). Update this file at the end of each phase.

---

## Locked Architectural Decisions

- **Hardware & peripheral**: Standard positional RC PWM servos driven via
  ESP32-S3 **LEDC** at 14-bit resolution (`50–333 Hz`, `300–2700 µs`). Up to 8
  instances (8 LEDC channels) sharing up to 4 timers by `pwm_freq_hz`
  (reference-counted pool); zero contention with MCPWM (`actuator.pwm_dir`).
- **Module identity**: `actuator.servo_pwm`, `type_id: 0x23`, `realtime: any`.
  Standalone directly-commanded actuator (no `kActuatorInterface`). Automatically
  registered in `Core::m_actuators` via category `actuator.*`.
- **Component layout**: Mirrors `motor_hal` + `mod_motor`:
  - `firmware/components/servo_hal/` — ESP-IDF LEDC driver & pool (no `diag`).
  - `firmware/components/mod_servo/` — pure module logic + `hardware.hpp` seam +
    `src/idf/` bridge.
  - `host/vdev/src/servo_hw_sim.cpp` — simulated 8-channel / 4-timer LEDC
    backend for `drivelink-vdev`.
- **Concurrency & safety**:
  - `servo_hal` serializes `writeDuty` and `stop` per channel with a
    `portMUX_TYPE` spinlock (< 1 µs, non-blocking, RT-safe).
  - `mod_servo` uses atomic `m_stop_epoch`, `m_stopped`, and precomputed atomic
    `park_ticks` + `hold_park` state.
  - `Core::Instance` is **unchanged**: `emergencyStop()` enforces `disarm_mode`
    (`stop_pwm` default, or `hold_park` unless `DriverFault` / `ConfigInvalid`),
    and `~ServoPwm()` / `~ServoHal()` forces PWM low and frees hardware on
    teardown/shutdown.
- **Strict mutability**: `pwm_pin` and `pwm_freq_hz` are `reboot_required`;
  `trim` and `max_speed` are live; all calibration, soft-limit, `invert`,
  `disarm_mode`, and `park_position` params are `locked_while_armed`.
- **Actions**: `release` and `park` (`runs_in: loop`), refused with
  `Result::NotArmed` while disarmed.

---

## Branch & PR Workflow

- **Feature branch**: `servo_module` (created from `main`, seeded with the
  planning docs from `servo_module_requirements`).
- **Per-phase branches**: Each phase branches off the latest `servo_module`
  as `servo_module-phase-<N>` (e.g. `servo_module-phase-1`), updates this
  `status.md` file, passes its phase validation gate, and opens a **PR into
  `servo_module`** (naming what ran locally and what is left to CI).
- **Final promotion**: After Phase 5 is merged into `servo_module` and full
  validation (`python tools/validate.py full`) + bare-board checks are
  recorded, open a final **PR from `servo_module` into `main`**.

---

## Phases

States: `planned`, `in progress`, `in review`, `merged`.

| Phase | Branch | Plan | Scope | Validation Gate | State | PR |
|---|---|---|---|---|---|---|
| Phase 1 | `servo_module-phase-1` | [phase-1.md](phase-1.md) | Protocol YAML (`actuator.servo_pwm.yaml`, `diag_codes.yaml`) & generator outputs | `python tools/validate.py --only gen` | merged | [#141](https://github.com/taruntom1/drivelink_v2/pull/141) |
| Phase 2 | `servo_module-phase-2` | [phase-2.md](phase-2.md) | Pure `mod_servo` logic, `hardware.hpp` seam & native unit/RT/concurrency tests | `python tools/validate.py --only gen native` | merged | [#143](https://github.com/taruntom1/drivelink_v2/pull/143) |
| Phase 3 | `servo_module-phase-3` | [phase-3.md](phase-3.md) | `servo_hal` (LEDC pool + spinlock), IDF backend, `main.cpp` registration & READMEs | `python tools/validate.py --only gen native fw fw-nolog` | merged | [#144](https://github.com/taruntom1/drivelink_v2/pull/144) |
| Phase 4 | `servo_module-phase-4` | [phase-4.md](phase-4.md) | `vdev` simulated LEDC backend & `host/test/servo_smoke.py` integration | `python tools/validate.py quick` (host + vdev smoke) | merged | [#146](https://github.com/taruntom1/drivelink_v2/pull/146) |
| Phase 5 | `servo_module-phase-5` | [phase-5.md](phase-5.md) | Deferred checks in `plans/hardware-checklist.md`, bare-board verification & `plans/hardware-log.md` | Bare-board checks + `python tools/validate.py full` | merged | [#147](https://github.com/taruntom1/drivelink_v2/pull/147) |
| Promote | `servo_module` -> `main` | — | Merge completed `servo_module` feature branch into `main` | All CI jobs green on `servo_module` -> `main` PR | in review | [#148](https://github.com/taruntom1/drivelink_v2/pull/148) |

---

## Session Continuation Prompt

Copy-paste into a new session to execute the next phase:

```text
Continue the DriveLink `actuator.servo_pwm` module implementation from `plans/servo/status.md`.
Read `plans/servo/status.md`, `plans/servo/requirements.md`, and the next unstarted phase plan (`plans/servo/phase-<N>.md`), along with all relevant `CLAUDE.md` files along the paths you touch.
Branch `servo_module-phase-<N>` from the latest `servo_module` feature branch, implement the phase completely, run its validation gate with zero warnings, update `plans/servo/status.md`, and prepare/open a PR into `servo_module` summarizing what ran locally and what is left to CI.
```

---

## Cross-Phase Notes

- Before editing any file, follow the repository's rule to read each `CLAUDE.md`
  along the directory path from root to the edited file.
- Remember that adding a new type updates `kDescriptorHash` in
  `protocol/include/drivelink/protocol/gen/registry.hpp` and `docs/protocol/registry.md`.
  Check for any host/native discovery tests asserting exact type counts in
  Phases 1, 2, and 4.
- Do not hand-edit any generated header or doc under
  `protocol/include/drivelink/protocol/gen/` or `docs/protocol/`.
