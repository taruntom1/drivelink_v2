# Phase 1 — Protocol Definitions & Generated Outputs

**Requirements covered**: `REQ-SCOPE-1`, `REQ-MOD-1`, `REQ-MOD-3`, `REQ-PARAM-1`,
§3 (Wire Interface), §5 (Diagnostics).

---

## Goal

Define the `actuator.servo_pwm` module descriptor and its diagnostic codes in
`protocol/defs/`, regenerate all protocol C++ headers and Markdown docs, and
confirm generator validation passes cleanly.

---

## Detailed Changes

### 1. New module definition: `protocol/defs/actuator.servo_pwm.yaml`
Create `protocol/defs/actuator.servo_pwm.yaml` with:
- `type: actuator.servo_pwm`
- `type_id: 0x23`
- `realtime: any`
- `description`: Concise summary of the RC PWM positional servo actuator.

Item ID layout (following the repo's readable block convention; IDs are
permanent once published):

| ID | Kind | Name | Type | Unit | Limits / Values | Default | Flags / Keys |
|---|---|---|---|---|---|---|---|
| `1` | `param` | `pwm_pin` | `u8` | — | GPIO policy | `0xFF` | `flags: [reboot_required]`, `gpio: true` |
| `2` | `param` | `pwm_freq_hz` | `u16` | `Hz` | `50..333` | `50` | `flags: [reboot_required]` |
| `3` | `param` | `min_pulse_us` | `u16` | `us` | `300..2700` | `1000` | `flags: [locked_while_armed]` |
| `4` | `param` | `max_pulse_us` | `u16` | `us` | `300..2700` | `2000` | `flags: [locked_while_armed]` |
| `5` | `param` | `min_angle` | `f32` | `rad` | `-6.2831855..6.2831855` | `-1.5707964` | `flags: [locked_while_armed]` |
| `6` | `param` | `max_angle` | `f32` | `rad` | `-6.2831855..6.2831855` | `1.5707964` | `flags: [locked_while_armed]` |
| `7` | `param` | `limit_min` | `f32` | `rad` | `-6.2831855..6.2831855` | `-1.5707964` | `flags: [locked_while_armed]` |
| `8` | `param` | `limit_max` | `f32` | `rad` | `-6.2831855..6.2831855` | `1.5707964` | `flags: [locked_while_armed]` |
| `9` | `param` | `invert` | `bool` | — | — | `false` | `flags: [locked_while_armed]` |
| `10` | `param` | `disarm_mode` | `enum` | — | `{stop_pwm: 0, hold_park: 1}` | `stop_pwm` | `flags: [locked_while_armed]` |
| `11` | `param` | `park_position` | `f32` | `rad` | `-6.2831855..6.2831855` | `0` | `flags: [locked_while_armed]` |
| `12` | `param` | `trim` | `f32` | `rad` | `-0.5..0.5` | `0` | live |
| `13` | `param` | `max_speed` | `f32` | `rad/s` | `0..100` | `0` | live |
| `256` | `signal` | `target_position` | `f32` | `rad` | — | — | — |
| `257` | `signal` | `applied_position` | `f32` | `rad` | — | — | — |
| `258` | `signal` | `applied_pulse_us` | `f32` | `us` | — | — | — |
| `259` | `signal` | `output_active` | `bool` | — | — | — | — |
| `260` | `signal` | `waiting_for_command` | `bool` | — | — | — | — |
| `512` | `input` | `position_sp` | `f32` | `rad` | `-6.2831855..6.2831855` | — | `testgen: true` |
| `768` | `action` | `release` | — | — | — | — | `runs_in: loop` |
| `769` | `action` | `park` | — | — | — | — | `runs_in: loop` |

*Notes*:
- Keep item descriptions clear and concise so every descriptor record stays well
  within the generator's `1024`-byte payload limit check.
- Verify no `source` items exist (forbidden on `actuator.*`).

### 2. Diagnostics: `protocol/defs/diag_codes.yaml`
Add three codes under `source: actuator_servo_pwm` (resolved automatically from
`actuator.servo_pwm` type_id `0x23`):
- `code: 1`, `name: InitFailed`, `severity: error`, `kind: record`,
  `clears: false`, `arg0: "stage (1 pwm_pin unset, 2 LEDC setup failed - esp_err ESP_ERR_NOT_FOUND when all 8 channels or 4 frequency timers are taken; core 0x100..0x103 retain their meaning)"`, `arg1: unused`.
- `code: 2`, `name: DriverFault`, `severity: error`, `kind: latched`,
  `disarms: true`.
- `code: 3`, `name: ConfigInvalid`, `severity: warning`, `kind: latched`,
  `blocks_arm: true`.

### 3. Regenerate & verify
Run:
```bash
python tools/gen/gen.py
```
Expected generated/updated files:
- `protocol/include/drivelink/protocol/gen/type_actuator_servo_pwm.hpp` (new)
- `protocol/include/drivelink/protocol/gen/types.hpp` (updated `kTypeTable`)
- `protocol/include/drivelink/protocol/gen/diag_codes.hpp` (updated codes)
- `protocol/include/drivelink/protocol/gen/registry.hpp` (updated `kDescriptorHash`)
- `docs/protocol/types/actuator.servo_pwm.md` (new)
- `docs/protocol/diag-codes.md` (updated)
- `docs/protocol/registry.md` (updated hash)

Check whether any generator test in `tools/gen/tests/` or protocol test in
`protocol/test/` hardcodes the type count or hash and update only if needed.

---

## Exit Gate

- [ ] `python tools/gen/gen.py --check` exits 0.
- [ ] `python tools/validate.py --only gen` passes with zero errors/warnings.
- [ ] Generated `type_actuator_servo_pwm.hpp` and `docs/protocol/types/actuator.servo_pwm.md` match [requirements.md](requirements.md) §3 & §5 exactly.
- [ ] Update [status.md](status.md) Phase 1 -> `in review`, and open PR `servo_module-phase-1` -> `servo_module`.
