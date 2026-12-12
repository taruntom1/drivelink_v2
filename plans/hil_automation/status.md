# HIL automation — Status

[Design](design.md) · [Roadmap](roadmap.md). Phases A1–B1 were PRs into the
`hil_automation` feature branch (cut from `aux_controller` at `d4b85be` on
2026-12-07), which merged into `aux_controller` (#220) and reached `main`
with the early aux promote on 2026-12-10; the branch is retired. Phases C1–E
wait for the RP2350; each is now a PR into `main` from
`hil_automation-phase-<id>`, branched from `main`.

States: planned, in progress, in review, merged. A phase split into
sub-phases gets one row per sub-phase.

| Phase | Scope | State | PR |
|---|---|---|---|
| Plan | Design, roadmap and status | merged | [#200](https://github.com/taruntom1/drivelink_v2/pull/200) |
| A1 | Bench library ([plan](phase-a1.md)) | merged | [#201](https://github.com/taruntom1/drivelink_v2/pull/201) |
| A2 | pytest harness, inventory and lock ([plan](phase-a2.md)) | merged | [#202](https://github.com/taruntom1/drivelink_v2/pull/202) |
| A3 | Runner, evidence, stack gate, safety rule text ([plan](phase-a3.md)) | merged | [#204](https://github.com/taruntom1/drivelink_v2/pull/204) |
| A4 | Conformance suite, affected selection ([plan](phase-a4.md)) | merged | [#208](https://github.com/drivelinkorg/drivelink_v2/pull/208) |
| B1 | Nightly and dispatched runs ([plan](phase-b1.md)) | merged | [#209](https://github.com/drivelinkorg/drivelink_v2/pull/209) |
| C1 | Fixture firmware skeleton, protocol, reset lines, harness v1 | paused (no RP2350 yet) | |
| C2 | Capture, GPIO, quadrature, fixture tests | paused (no RP2350 yet) | |
| D | Plant, BNO055 and UART emulators | paused (no RP2350 yet) | |
| E | Aux bus tap and fault injection | paused (no RP2350 yet) | |
| Promote | `hil_automation` → `aux_controller` (#220), then `main` with the aux promote | merged | [#221](https://github.com/drivelinkorg/drivelink_v2/pull/221) |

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
  is a PR into it. Superseded on 2026-12-10: the remaining phases branch
  from `main` and open their PRs into `main`.

Decided with the user on 2026-12-10.

- **Fixture for all HIL work.** The RP2350 is the only HIL fixture. It
  replaces the STM32H723 that aux Phase 12 named (roadmap, Phase E; design
  §12.5), so the H723 is free for other work. The planning documents live in `plans/hil_automation/`.

## Handoffs

One short note per finished phase or sub-phase:

- what later phases can now use, with links to the READMEs,
- known limits,
- deviations from the design.

**Plan.** PR #200 added the design, roadmap and status.

**A1.** The [bench library](../../host/test/bench/README.md) is available for
A2's fixtures. Shared layout recovery applies to the TCP and PTY vdev
workflows as well as physical serial. The IMU calibration refs belong to the
temporary IMU instance and are removed with it. The vdev model, async and link
tests also use the shared launcher. `gen`, `native`, `host-win` and
`host-linux` passed. Physical checks are recorded in the
[hardware checklist](../hardware-checklist.md#hil-phase-a1-bare-board-regression).

**A2.** The [HIL pytest harness](../../host/test/hil/README.md) (`--target vdev|bench`,
strict `@pytest.mark.hil`, explicit `HIL deferred tests` summary and `deferred.json`,
`evidence`, `layout`, `console`/`aux_console` fixtures) and the
[bench library](../../host/test/bench/README.md) `inventory` (`bench.local.toml`,
template in [bench.example.toml](../../docs/bench.example.toml)) and `lock`
(`build/hil/bench.lock` with stale-PID takeover) modules are ready for A3's
`tools/hil.py`. All §8.1 workflows and the 22 `uart_comm` tests under
`image='hil-app'` are collected in `host/test/hil/`, with `host-hil-harness-unit`
and `host-hil-vdev` replacing `host-identity`, `host-servo` and `host-aux` while
retaining `host-integration`. `gen`, `native`, `host-win` and `host-linux` passed
with zero compiler warnings, and the 13 bare normal-image tests passed on COM3
after fixing `smoke_safety_firmware.py`'s stale `accepted=(1,)` expectation on
`limits.loops` capacity rejection to `accepted=(4,)` (`Result::NoMemory` /
`Detail::Capacity`). Pin-driving, `bench`/`hil-app` image, COM4 console stack,
and OTA binary checks remain deferred.

**A3.** The main-board runner manages the normal, bench and UART HIL builds,
uses the shared bench lock, restricts standing approval to GPIOs declared
unconnected, and records each attempt, restore checks and recovery paths.
See [automated runs](../../docs/development.md#automated-bench-runs) and
[bench recovery](../../docs/bench.md#hil-runner-and-recovery). The local
gen, native, aux-native, host-win and hil-unit checks passed. All three
firmware images built with verified identities. Hosted CI checks the full
matrix. COM4 and a verified bench inventory were unavailable. The two
bare-bench passes, real UART HIL campaign and per-image stack baseline are
recorded as deferred in the [hardware checklist](../hardware-checklist.md#phase-a3-automated-criteria).
A 2026-12-08 review fixed the Windows guarded flash (wrong interpreter, and
PID-based delegation broken by venv launchers) and a recovery record that a
failed restore flash could leave uncleared. It moved run folders beside the
shared lock, and made `preflight` and `bench_fw.py` flashes honour the lock.
Five hardware-only questions it raised joined the A3 gate in the checklist.
Later phases can rely on `bench.lock.require_bench_access` for any new bench
entry point. PR #204 merged on 2026-12-08 after three CI fixes: the offline
aux recovery tests isolate the bench lock, the GUI OTA lost-reboot test waits
for a refreshed status, and GUI cleanup checks wait for vdev to release its
client slot (`Fixture::groupsAfterDisconnect`). B1 completed the physical A3
gate and seeded the per-image stack baselines. See the
[hardware checklist](../hardware-checklist.md#phase-a3-automated-criteria).

**A4.** Descriptor-driven module conformance ([test_conformance.py](../../host/test/hil/test_conformance.py),
[_conformance.py](../../host/test/hil/_conformance.py)) exercises all hostable
module types via `drivelink-cli types` (auto-wiring `ref` companions, checking
defaults, bounds/clamping, wire refusals, `save`+`reboot` persistence, live
sweeps, 0-arg no-blob actions, and clean layout removal). On `vdev`
(`test_conformance_pinless` in `host-hil-vdev`), all 12 registered types pass
while the 5 hardware-only entries in `kTypeTable` are recorded in
`unregistered`; on `bench`, `test_conformance_pinless` and pin-gated
`test_conformance_gpio` split pinless and `harness.unconnected` GPIO types, and
peer/sensor types (`imu.bno055`, `link.aux`, `*.aux_*`) are documented in
`BENCH_EXCLUSIONS`. `tools/hil.py` adds `affected BASE [--worktree] [--json]`
and `run --affected BASE [--worktree]` for path-based suite and `-k`
selection, and [adding-a-module.md](../../docs/adding-a-module.md#3-checks)
documents the conformance and `AFFECTED_RULES` steps. On 2026-12-08, physical
bench conformance passed on COM3 (`1cdbd446ff38`, unloaded with
`unconnected = [39, 40, 41, 42, 47]`, run `20261208-100353-c2fb205`: 5 pinless +
5 local GPIO module types verified with 0 reruns, normal firmware and disarmed
layout restored, reviewed via `hil.py review`, and logged in
[hardware-log.md](../hardware-log.md)), after fixing `SlotFlash.program` in
`tools/bench_fw.py` to set `loader.sync_stub_detected = True` so `esptool v4.11`
reuses the verified stub loader instead of failing on double upload (settling
that A3 physical-gate review question in the
[hardware checklist](../hardware-checklist.md#phase-a3-automated-criteria)).
The [#208 review](https://github.com/drivelinkorg/drivelink_v2/pull/208#issuecomment-7514565666)
then made the run account for every type (`EXPECTED_UNREGISTERED`,
`check_accounting()`), classify every 0-arg action (`ACTION_POLICY`), plan its
recovery record before any change, tighten `--affected`, and guard the flash's
esptool 4.x dependency ([plan step 7](phase-a4.md#steps)). Bench conformance
passed again from a clean tree: run `20261208-112614-04187c9` (`dirty: false`).

## Notes for later phases

- **Multi-controller support (planned 2026-12-10,
  [design](../multi_controller/design.md), [roadmap](../multi_controller/roadmap.md)).**
  - Neither main MCU keeps a text console (D-38). Multi-controller M4c moved
    the A3 stack gate and the loop-affinity smoke onto structured data read
    over the link (`GetTaskStats`), and M5 retired the S3 console and removed
    `MainBoard.console` / the main `console` fixture (only `aux_console`
    remains).
  - M8 changes the inventory to several main boards (the S3 and a WeAct
    STM32H723) with one lock per board, flashing per board kind, and the
    nightly covering both.
  - M1 moves the S3 IDF project to `firmware/targets/esp32s3/` and renames
    the firmware checks (`fw-s3`, …), which touches `tools/hil.py`,
    `bench_fw.py` and validation. The private nightly uses the existing
    `tools/hil.py` interface at the tested commit (multi-controller D-78).

- **Promoted early (2026-12-10).** The work so far reached `main` through
  the `aux_controller` promote; `hil_automation` and its CI push trigger are
  retired. Remaining phases branch from `main`, with no sync step. Aux
  Phases 9–12 also go into `main`, so expect conflicts in `host/test/aux_*`
  and `docs/bench.md` between open PRs of both lines.
- **Nightly.** The private control repo now resolves `main` for scheduled
  runs and comments on PRs whose base is `main`
  ([drivelink-hil-ops#1](https://github.com/drivelinkorg/drivelink-hil-ops/pull/1)).
- **CI.** A3 added the `hil-unit` check and CI job. Each phase PR into
  `main` is its gate.
- **A2.** pytest 9.2.0 is available on the Windows bench PC and pytest 9.0.2
  in Ubuntu 26.04 WSL. The host workflow and `tools/setup_linux.sh` do not
  explicitly provision pytest. Ensure CI installs it when the new harness
  starts using it. The A1 library tests use `unittest`.
- **A2.** Windows serial traps from `docs/bench.md` that the harness must
  handle:
  - The first open after a flash resets the board and loses the first
    command.
  - Status frames queue up on the CH343, so never time anything with host
    clocks.
  - Native USB DTR/RTS transitions can trigger `ESP_RST_USB` if opened. Open
    any aux console capture (`COM5`) with DTR/RTS inactive.
- **A2.** The host PC bugchecked (0xD1) once on the CH343. The runner's
  rerun-once rule covers it. Count reruns so a pattern shows.
- **A3.** `wsl_serial.py run` takes COM3 away from Windows while it is lent.
  The lock must cover it, and agent/ROS suites need their own image and lend
  steps.
- **A3.** `bench_fw.py` builds `bench|normal|xip|debug|ota-image`. The
  HIL app (`firmware/test/uart_comm`) has no mode yet.
- **A3.** Keep `-p no:pytest_embedded` in `host/test/hil/pytest.ini` (or pass
  `PYTEST_DISABLE_PLUGIN_AUTOLOAD=1`) so ESP-IDF's `pytest-embedded` plugin does
  not collide with `--target`; CMake uses `Python3_FIND_STRATEGY LOCATION` /
  `Python3_FIND_REGISTRY LAST` so `PATH`'s Python matches CI. On Windows, running
  Debug host binaries directly requires `C:\Qt\Tools\mingw1310_64\bin` on
  `PATH`.
- **A3.** Detailed HIL run execution logging (runner step logs, CLI command
  transcripts, log retention) was scoped to A3 alongside `tools/hil.py` and
  `report.json`.
- **C1.** The pins collide. DriveLink's actuator PWM and DIR bench pins
  (4/5) are also the aux I2C pins, and 10–13 are aux SPI. `aux_bus_bench`
  uses 14 and 15 as `boot0`. Design §12.5 has the tentative harness v1
  plan. Check it against the [board state](../hardware-checklist.md#board-state)
  before wiring, and ask before driving anything new.
- **E.** Decided early (2026-12-10): the RP2350 replaces the STM32H723 in
  aux Phase 12. Phase E's fixture covers the aux Phase 12 digital checks.
- A `hil-phase` skill like `.claude/skills/aux-phase/` would run the
  roadmap's workflow. Add it when a phase starts if the user wants it.
- Nothing in the repo may be named `aux`, with or without an extension:
  Windows reserves the name.
