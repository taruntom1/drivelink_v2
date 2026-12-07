# HIL automation — Status

[Design](design.md) · [Roadmap](roadmap.md). Feature branch `hil_automation`,
cut from `aux_controller` at `d4b85be` on 2026-12-07. Each phase or
sub-phase is a PR from `hil_automation-phase-<id>` into `hil_automation`.

States: planned, in progress, in review, merged. A phase split into
sub-phases gets one row per sub-phase.

| Phase | Scope | State | PR |
|---|---|---|---|
| Plan | Design, roadmap and status | in review | [#200](https://github.com/taruntom1/drivelink_v2/pull/200) |
| A1 | Bench library ([plan](phase-a1.md)) | in progress (plan written) | |
| A2 | pytest harness, inventory and lock | planned | |
| A3 | Runner, evidence, stack gate, safety rule text | planned | |
| A4 | Conformance suite, affected selection | planned | |
| B | Nightly and dispatched runs (self-hosted runner) | planned | |
| C1 | Fixture firmware skeleton, protocol, reset lines, harness v1 | planned | |
| C2 | Capture, GPIO, quadrature, fixture tests | planned | |
| D | Plant, BNO055 and UART emulators | planned | |
| E | Aux bus tap and fault injection | planned | |
| Promote | `hil_automation` → `aux_controller` or `main` | planned | |

## Decisions

Decided with the user on 2026-12-07 during the brainstorm.

- **Where runs execute.** A local runner (`tools/hil.py`) on the bench PC,
  plus a self-hosted GitHub runner. The self-hosted runner runs nightly
  and on maintainer-dispatched refs, never on `pull_request`.
- **Fixture.** RP2350 (Pico 2 class), with RP2040 as the fallback.
- **Pin safety.** Standing approval for pins the inventory declares,
  under design §9's conditions. Powered tests still ask per run. The
  wording goes into `CLAUDE.md` and `docs/bench.md` in A3. Until then the
  present rule holds.
- **Loopback.** No DriveLink self-loops. The DriveLink↔fixture harness is
  the loopback. The fixture keeps a self-qualification loop, and the S3↔S3
  aux harness stays (design §11).
- **Branching.** `hil_automation` comes from `aux_controller`. Each phase
  is a PR into it. The planning documents live in `plans/hil_automation/`.

## Handoffs

One short note per finished phase or sub-phase:

- what later phases can now use, with links to the READMEs,
- known limits,
- deviations from the design.

**Plan.** This PR adds `design.md`, `roadmap.md` and this file. There is no
code. The next step is A1: plan it with the user, following the roadmap's
workflow.

## Notes for later phases

- **CI.** `ci.yml` filters jobs only for PRs into `aux_controller` (the
  `changes` job checks `BASE_REF = aux_controller`). A PR into
  `hil_automation` runs every job, and pushes to `hil_automation` don't
  trigger CI, because `push.branches` is `[main, aux_controller]`. A1 or A3
  decides whether to extend both to `hil_automation`. That is a CI change,
  so the PR runs the full gate (`docs/development.md`, "Checks before a
  PR").
- **Sync.** `aux_controller` is still active (Phases 9–12 are planned).
  Sync it into `hil_automation` before each phase (roadmap, Workflow 1).
  Expect conflicts in `host/test/aux_*` and `docs/bench.md`, because aux
  phases edit them too.
- **A1.** `motor_smoke.py`'s `Device`, `preflight` and `restore` (lines
  71–151) are imported by about ten scripts, and
  `integration.py` imports `retryable_rejection` from it. Keep these
  exports until the last importer has moved. `test_host_retry.py` tests
  `Device`.
- **A1.** Python 3.14.10, pytest 9.2.0 and pyserial 3.5 are on the bench PC
  (checked 2026-12-07). The CI images are unchecked.
- **A1.** `aux_bus_bench.restore_layout` is the restore to build on. It
  handles safe mode, uncertain mutations (it reconciles the pending state
  before SAVE) and the recovery record. `save_recovery` opens with `'x'`, so
  an existing record stops a run, on purpose.
- **A2.** Windows serial traps from `docs/bench.md` that the harness must
  handle:
  - The first open after a flash resets the board and loses the first
    command.
  - Status frames queue up on the CH343, so never time anything with host
    clocks.
  - Close the COM4 capture before a cleanup reboot. Open it with DTR/RTS
    inactive.
- **A2.** The host PC bugchecked (0xD1) once on the CH343. The runner's
  rerun-once rule covers it. Count reruns so a pattern shows.
- **A3.** `wsl_serial.py run` takes COM3 away from Windows while it is lent.
  The lock must cover it, and agent/ROS suites need their own image and lend
  steps.
- **A3.** `bench_fw.py` builds `bench|normal|xip|debug|ota-image`. The
  HIL app (`firmware/test/uart_comm`) has no mode yet.
- **C1.** The pins collide. DriveLink's actuator PWM and DIR bench pins
  (4/5) are also the aux I2C pins, and 10–13 are aux SPI. `aux_bus_bench`
  uses 14 and 15 as `boot0`. Design §12.5 has the tentative harness v1
  plan. Check it against the [board state](../hardware-checklist.md#board-state)
  before wiring, and ask before driving anything new.
- **E.** The aux Phase 12 plan names an STM32H723 fixture
  (`plans/aux_controller/implementation.md`, Phase 12). No H723 code
  exists. Decide there whether the RP2350 replaces it.
- A `hil-phase` skill like `.claude/skills/aux-phase/` would run the
  roadmap's workflow. Add it when a phase starts if the user wants it.
- Nothing in the repo may be named `aux`, with or without an extension:
  Windows reserves the name.
