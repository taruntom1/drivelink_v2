# Cascade control

[`cascade.hpp`](include/cascade.hpp) is the control logic of `controller.cascade_pid` as a pure library: the three modes, the mode switch with bumpless transfer, the hold until a fresh command, the duty and velocity limits, and the two [PID kernels](../pid/README.md). [mod_motor](../mod_motor/README.md)'s `controller.cascade_pid` wraps it in core bindings, and the aux controller's closed-loop channels build the same source, so a motor behaves the same under either.

It is pure C++20 (no IDF, RTOS, core, logging or allocation) and depends only on `pid`. Namespace `cascade`.

## Interface

`cascade::Cascade` has the public kernels `vel` and `pos` (gains and state; the owner binds or sets them) and the outputs of the last step: `duty`, `velocity_target` and `waiting`.

- `step(Step)` runs one control step and returns the duty. A `Step` carries the mode, the measured position and velocity, the active mode's setpoint (`input`), whether a command for it is **fresh**, dt and both limits.
- `armTransition(armed)`: both PIDs and the holds clear; the next step initializes duty and velocity to zero and position to the measurement. Disarmed, every step drives zero.
- `modeChanged()`: armed, the next step captures the current feedback, holds the previous duty within the limits and presets both integrators (`pid::Kernel::track`) without derivative kick. Either way it waits for a fresh command, and the switch step itself ignores one.
- `resetIntegrators()`: both PID histories.

The modes (the `mode` param's values): `OpenLoop` applies the held duty within `duty_limit`; `Velocity` runs the velocity PID toward the held velocity within `velocity_limit`; `Position` runs the position PID into the velocity PID. Until a fresh command arrives the cascade holds the previous duty, the measured velocity or the measured position, as the mode requires; the setpoint is captured, not followed, while `fresh` is false.

**Freshness belongs to the caller.** The cascade never looks at time. DriveLink's wrapper passes `fresh` when the active input's receipt is newer than the last mode change or arm transition; the aux passes it when the command counter changed (design §9.3). A nonfinite measurement drives zero and resets both PIDs; the feedback reports its own fault.

## Rules

- One task owns a cascade: every method runs there.
- Keep it free of firmware dependencies other than `pid`: the aux controller builds it from this directory.
- A behaviour change here changes `controller.cascade_pid` and the aux closed-loop channel together; the controller's tests in `test_motor_modules.cpp` are its contract.

Native tests: [`test_cascade.cpp`](../../test/native/tests/test_cascade.cpp) for the library alone, [`test_motor_modules.cpp`](../../test/native/tests/test_motor_modules.cpp) through the core.
