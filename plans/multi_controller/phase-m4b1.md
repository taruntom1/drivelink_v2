# Phase M4b1 — Explicit units, type needs, the device checker, S3 pools

Next: done. M4b1 is in review; M4b2 starts when the user says so.

Approved 2026-12-11. Base: `multi_controller-v13` at `750142b` (M4a merged;
`main` unchanged since `f104ef3`). The PR targets `multi_controller-v13`.
Estimated 3,800–4,600 changed lines excluding generated output, one PR.
D 8, I 9.

## Agreed decisions

Logged as D-86 to D-96 in [decisions.md](decisions.md).

1. **Wire flag.** `ItemFlag::HwUnit = 0x0200` marks unit params, inside
   the core v13 bump. Hosts treat it like `Gpio` (D-86).
2. **Unset units.** A unit param is u8, default `0xFF` (none), with a loose
   0..254 descriptor range. A peripheral pin without its unit is refused
   with `UnitRequired`. The device never picks a unit. Tests, scripts and
   conformance set units until M12 (D-87, D-69).
3. **Checker memory.** The workspace is caller-provided (layout state and
   one instance's delta). Core owns one, allocated at setup and shared by
   boot and the config task. No task stack grows (D-88). Built as the
   incremental `hwcaps::LayoutChecker` (`reset`, `check`, `commit`), since
   the core validates entry by entry and keeps only valid entries; the
   claim arrays stay on the stack.
4. **Default layouts.** Every main board's YAML carries `default_layout`.
   The S3 keeps today's two loops. The WeAct gets the same loops on core 0
   now, and M7 adds its modules. Core's factory lambda goes (D-89).
5. **Names.** Unit params are named `unit`, annotated
   `unit_of: <pin param | group>`:
   - `pwm_dir` and `servo_pwm`: `unit_of: pwm_pin`;
   - `quadrature`: `unit_of: enc`;
   - `bus.spi`: `unit_of: bus`;
   - `servo_pwm` also gets `ledc_timer` (`sub_unit_of: pwm_pin`), none on
     boards without LEDC;
   - `bus.i2c` and `imu.bno055` rename `port` to `unit` (same ids).

   The peripheral follows from the MCU (D-90).
6. **Details.** `PinConflict` stays 23. `NoSuchPin`, `PinReserved`,
   link-only and closed pins stay 24. `TooManyClaims` is 30 (Capacity).
   New details from 64: PinUnsafeAtReset, PinInputOnly, PinFunction,
   UnitRequired, InvalidUnit, UnitPinMismatch, GroupMismatch,
   ChannelConflict, UnitBusy, FrequencyConflict. `PoolExhausted` maps to
   UnitBusy defensively (D-91).
7. **`function` is required** on every gpio param. Fixtures gain
   annotations, and `checkPins` goes (D-92).
8. **Unsafe-at-reset outputs are refused** on every board: S3 straps 0, 3,
   45 and 46, and the WeAct's `PA15`. Inputs stay allowed (D-93).
9. **S3 pool units are owned slots.** The LEDC channel and timer and the
   MCPWM group (unit / 3) go to IDF. IDF picks the MCPWM operator in the
   group and the PCNT unit (D-94).
10. **Bench gate.** The bare suite, the UART HIL campaign, the Phase 7
    two-devkit aux smoke (disarmed), and the `core_cfg` and `main` stack
    marks after a SAVE with a full layout (D-95).
11. **Pin needs live in the type descriptors** (asked during step 1).
    `TypeDesc` carries `pin_needs` (`PinNeed{param_id, function, group,
    unit_param_id, sub_unit_param_id}`) and `frequency_param_id`, so test
    and fixture types get needs too. `hwcaps/gen/type_needs.hpp` goes, and
    `protocol::defs::PinFunction` mirrors `hwcaps::PinFunction`, checked by
    `protocol/test/test_pin_needs.cpp` (D-96).
12. **Bench pin approval** (asked 2026-12-11, before step 8): drive output
    pins on the unloaded S3 (motor and driver supply off) for the
    `hil.py` bare and UART HIL suites, the direct `motor_smoke.py
    --no-motor --pool-check --freq-check` and `servo_smoke.py --no-servo
    --pool-check` runs, and the Phase 7 two-devkit aux smoke, disarmed.
    The layout and settings are restored after each run.

## Checklist

- [x] 0. Branch, this plan, status rows, decisions D-86 to D-95, roadmap
  link, design §5.
- [x] 1. Definitions and generator: `unit_of`/`sub_unit_of` keys,
  required `function`, the `HwUnit` flag, pin needs in `TypeDesc` (D-96),
  unit params on the types, S3 counts out of descriptions, details 64–73,
  fixture annotations. The modules bind their unit params already (the
  core refuses unbound params at start); using them is step 5. Tests:
  `tools/gen/tests/test_gen.py`, `protocol/test/test_pin_needs.cpp`.
- [x] 2. `hwcaps` checker: `LayoutChecker`, `require_explicit_units` and
  `UnitRequired`, full frequency table reported, sub-unit on an MCU
  without frequency pools refused, a hwcaps 256-bit pin set for extra
  reserved pins (core's `PinSet` moved there), `claimsFor()`. Tests: `hwcaps/test/test_checker.cpp`,
  including zero allocations.
- [x] 3. Board `default_layout` in the YAML, generator and `Board`. The S3
  and WeAct layouts, and the board docs. Tests:
  `tools/hwcaps/tests/test_gen.py`, `hwcaps/test/test_boards.cpp`.
  Deviation: `default_layout` is one list of instances, the loops among
  them as `type: loop` entries, instead of separate `loops` and
  `instances` keys; names resolve through `protocol/defs/`. The generator
  checks structure, ranges, pins and loop placement; the native tests run
  the C++ checks when the core boots each board's layout (step 4). Aux
  board hashes stay as they were.
- [x] 4. Core: validation on the checker with the workspace, the details
  mapped, `checkPins` removed, boot from the board's default layout.
  Tests: `test_core_layout` (one refusal per detail, straps, units),
  `core_test_modules.hpp`, `test_core_boot`, `test_core_link`, module
  tests.
  The S3 pool tests now expect validation refusals (`InvalidUnit` for a
  9th LEDC channel, `FrequencyConflict` for a 5th frequency). The link
  tests already boot on the S3 board, so no link case moved. The GUI
  detail strings go with the host in step 6.
- [x] 5. Module seams carry units. S3 pools take explicit units, through
  the HALs, adapters, fakes and vdev sims. The aux S3 HAL passes the
  planner's units. Tests: native module tests, `aux-native`. READMEs.
  A taken unit is `ESP_ERR_INVALID_STATE`, one the MCU lacks
  `ESP_ERR_INVALID_ARG`. `bus.spi`'s unit picks SPI2 or SPI3 (more chip
  selects than the unit has fail the controller stage), and the I2C
  `port` fields are `unit` throughout. A module also refuses an unset unit
  at its pin stage, though validation refuses it first.
- [x] 6. Host: `HwUnit` in `libdrivelink`, the config file and schema,
  GUI unit names and detail strings, conformance, and test scripts with
  explicit units. Re-record the CLI golden output.
  **Deviation:** the GUI shows the unit number ("No unit" for none), not
  a peripheral name. The host has no pin needs (they stay off the wire,
  and the host compiles no module table), so names move to M13 on what
  M12 brings; the roadmap says so. A changed unit makes the host clear
  that entry's pins and units in the Clear phase and restage them, since
  it cannot tell which peripheral a unit names. The motor and servo
  smokes' pool checks now expect SET refusals (`InvalidUnit`,
  `UnitBusy`, `FrequencyConflict`) instead of a failed start. The golden
  output changed only in the descriptor and hwcaps hashes.
- [x] 7. Docs: `core.md`, `definitions.md`, `imu.md`, type pages,
  `hwcaps` and core READMEs, `docs/bench.md`, the guide data. Later
  scopes: M4b2, M7, M12.
  `core.md` gained a "Pins and units" table of the layout refusals and
  the board's factory layout. The guide's layout, servo and IMU walkthroughs
  set units, and its servo troubleshooting rows describe SET refusals. The
  generated guide data needed no change. M13 also changed (GUI unit names).
  The guide check needs Node, which this PC lacks: CI runs it.
- [x] 8. Local checks (`gen`, `native`, `fw-s3`, `fw-s3-hil-app`,
  `fw-nolog`, `aux-native`, `aux-s3`, `host-win`, `hil-unit`, `agent`,
  `ros`, `host-linux` as the PC allows, then `quick`) and the S3 bench
  gate, logged.
  All of these passed; `guide` needs Node, which this PC lacks, so CI runs
  it. Bench: bare-bench 27 pass (OTA deferred to M4c), UART 22 pass, the
  frequency check, and full-layout stack marks (`main` 2072 B, `core_cfg`
  2460 B free). The runner's pool cases cover the direct pool checks. The
  Phase 7 aux pair check moves to M4b2: the aux devkit was not connected.
- [x] 9. Status handoff, PR into `multi_controller-v13`, PR link in the
  status row.
