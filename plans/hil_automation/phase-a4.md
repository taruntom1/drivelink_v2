# Phase A4 — Conformance Suite & `--affected` Selection

[Roadmap](roadmap.md#phase-a--harness-runner-and-bare-board-automation-no-new-hardware) ·
[Design §7, §8.2](design.md#82-descriptor-driven-conformance) · [Status](status.md).
Branch `hil_automation_phase_a4` targets `hil_automation`. A3 is merged (`#204`).
`origin/aux_controller` has no new commits since `hil_automation` branched, so no sync PR is needed.

**Next:** Review and merge PR #208 into `hil_automation`.

## Goal

Provide descriptor-driven module conformance coverage across all hostable module types on `vdev` and `bench`, explicit bench exclusions with reasons, path-based `--affected` test selection in `tools/hil.py`, and module-authoring checklist updates in `docs/adding-a-module.md`.

## Decisions

| # | Decision | Why |
|---|---|---|
| D1 | **Pinless / GPIO split + bench exclusions.** `test_conformance_pinless` covers all 12 registered types on `vdev` (auto-wiring `ref` companions via `*.mock` and `bus.sim`) and non-excluded pinless types on `bench`. `test_conformance_gpio` runs on `bench` under a pin-gated `pool` using `harness.unconnected`. `imu.bno055`, `link.aux`, and `*.aux_*` are listed in `BENCH_EXCLUSIONS` with reasons. | Keeps pinless conformance runnable even without pin approval or loose GPIOs, respects A3's pin safety model, and satisfies design §8.2. |
| D2 | **Descriptor-driven CLI verification with explicit tables.** Verify defaults, `min`/`max`, numeric clamping (`core::checkValue`), wire refusals (`GpioNotAllowed`, `BadRef`, `ReadOnly`), CLI invalid-enum rejection, persistence of valid non-default values across `save` + `reboot`, and live `set` sweeps. Every 0-arg no-blob action is classified in `ACTION_POLICY`: `Run` with its exact allowed refusals, or `Skip` with a reason. An unclassified action fails before any change. `EXPECTED_UNREGISTERED` per target and `check_accounting()` make every hostable type count. | A new module needs no test code, only an explicit decision per action and per registration. A dropped module or a new action can't pass silently (review of #208). |
| D3 | **`tools/hil.py` `--affected` CLI & suite escalation.** Add `--affected BASE` (mutually exclusive with `--suite`/`--only`) to `hil.py run` plus a lock-free `hil.py affected BASE [--json]` subcommand, mapping paths to `bare` / `bare-bench` / `nightly` and `-k` expressions. Smoke scripts map to the tests that import them; `protocol/`, the harness and the runner run all of `bare-bench`; `uart_comm` runs all of `nightly`. An empty selection exits 0 with no run folder; a git error exits 3. | Ensures safety/stall and UART HIL regressions run when `core`/`mod_motor`/`uart_comm` change, while non-HIL changes exit cleanly without board I/O. |
| D4 | **Diff scope.** Default to `BASE...HEAD` via `validate.git` (matching `tools/validate.py --affected` without modifying `validate.py`) and `--no-renames`, so both sides of a move count, with an optional `--worktree` flag to include uncommitted staged, unstaged, and untracked changes. | Keeps CI/PR behavior identical to `validate.py --affected` while supporting local pre-commit bench runs. |

## Files

- `plans/hil_automation/phase-a4.md`, `plans/hil_automation/roadmap.md`, `plans/hil_automation/status.md`, `plans/hardware-checklist.md`
- `host/test/hil/_conformance.py`, `host/test/hil/test_conformance.py`, `host/test/hil/tests/test_conformance_unit.py`, `host/test/hil/README.md`
- `tools/hil.py`, `tools/tests/hil/test_runner.py`
- `docs/adding-a-module.md`, `docs/development.md`

## Steps

- [x] **1. Plan, roadmap, status, and checklist.**
  - Add `plans/hil_automation/phase-a4.md`, link it from `roadmap.md` and `status.md`, and add `HIL-CONFORMANCE` / `HIL-CONFORMANCE-GPIO` criteria to `plans/hardware-checklist.md`.
- [x] **2. Descriptor-driven conformance engine (`host/test/hil/_conformance.py`).**
  - Implement protocol descriptor constants, exact 32-bit value codec, bounds/clamping checks, coupled/aux-safe persisted value selection, loop selection, recursive `ref` companion provisioning, batched (`<= 64` refs) `set`/`get`/`get-pending`, wire refusal checks (`GpioNotAllowed`, `BadRef`, `ReadOnly`), live-param sweep, 0-arg no-blob actions, `BENCH_EXCLUSIONS`, `Detail::UnknownType` handling, and `preserve_layout` teardown.
- [x] **3. pytest conformance tests and offline unit tests (`host/test/hil/`).**
  - Add `test_conformance.py` (`test_conformance_pinless` for `vdev`/`bench`, `test_conformance_gpio` for `bench` pool).
  - Add `tests/test_conformance_unit.py` with a stateful fake `Device` covering loop selection, recursive companions, clamping, refusals, `> 64`-ref batch chunking, actions, unregistered `kTypeTable` entries, bench exclusions, and GPIO pin-pool deferral.
- [x] **4. `--affected` selection (`tools/hil.py` and `tools/tests/hil/test_runner.py`).**
  - Implement `changed_files()`, `AFFECTED_RULES`, `select_affected()`, `hil.py affected BASE [--worktree] [--json]`, and `hil.py run --affected BASE [--worktree]`.
  - Add offline unit tests in `tools/tests/hil/test_runner.py`.
- [x] **5. Documentation updates.**
  - Update `docs/adding-a-module.md`, `docs/development.md`, and `host/test/hil/README.md`.
- [x] **6. Software & physical bench verification and close-out.**
  - Run `hil-unit`, `gen`, `native`, `host-win` (including `host-hil-vdev`), and `hil.py affected` checks.
  - Fix `SlotFlash.program` in `tools/bench_fw.py` (`loader.sync_stub_detected = True` with unit assertion in `tools/tests/hil/test_runner.py`) after the first guarded flash hit `esptool v4.11` double-stub upload rejection, then recover run `20261208-095728-c2fb205`.
  - Run `python tools/hil.py run --suite bare --only test_conformance` on COM3 (`1cdbd446ff38`, unloaded, `unconnected = [39, 40, 41, 42, 47]`): run `20261208-100353-c2fb205` passed (5 pinless + 5 local GPIO module types, 6 excluded, `bus.sim` unregistered, normal image + disarmed layout restored), verified by `hil.py review 20261208-100353-c2fb205` and logged via `hil.py log --write`.
  - Update `plans/hardware-checklist.md` and `plans/hil_automation/status.md` with the A4 handoff and physical bench result.

- [x] **7. Review fixes ([review](https://github.com/drivelinkorg/drivelink_v2/pull/208#issuecomment-7514565666)).**
  - Plan every companion before `preserve_layout`, so the recovery record names every instance a killed run left; companion labels are unique per run.
  - Add `EXPECTED_UNREGISTERED`, `hostable`/`not_selected` in the summary, and `check_accounting()`. The GPIO test defers when any type is short of pins.
  - Replace the global refusal allowlist with `ACTION_POLICY`. Guess aux pins only on types with a `link` ref.
  - Isolate the unit tests from the real lock and `build/`. Add tests for the recovery record, crash recovery, cleanup, accounting, the action policy and aux-pin scope.
  - Rework `--affected` rules, add `--no-renames`, make a git error exit 3, and make an empty selection exit 0 without a run folder.
  - Refuse the guarded flash, before the port opens, unless esptool 4.x provides `ESPLoader.sync_stub_detected`, and make its unit assertion able to fail.
  - Re-run bench conformance from a clean commit: run `20261208-112614-04187c9` (`04187c9`, `dirty: false`) passed both cases, with accounting held and every action as `ACTION_POLICY` lists; reviewed and logged.

## Tests

- **Offline unit tests (`hil-unit`)**: `host/test/hil/tests/test_conformance_unit.py` and `tools/tests/hil/test_runner.py`.
- **Virtual device (`host-hil-vdev` in `host-win`)**: `test_conformance_pinless` verifies all 12 module types registered by `drivelink-vdev`.

## Gate

- `gen`, `native`, `hil-unit`, `host-win` (with zero compiler warnings and `host-hil-vdev` passing all 12 vdev module types).
- Bench conformance (`python tools/hil.py run --suite bare --only test_conformance`) passed on COM3 from a clean tree (run `20261208-112614-04187c9`: `test_conformance_pinless` 5/5 + `test_conformance_gpio` 5/5, `check_accounting()` held) and logged in `plans/hardware-log.md`. The earlier run `20261208-100353-c2fb205` ran a dirty tree.

## Bench runs

```powershell
python tools/hil.py status
python tools/hil.py run --suite bare --only test_conformance
python tools/hil.py review <run-id>
python tools/hil.py log <run-id>
```

## Exit criteria

- [x] `test_conformance_pinless` passes on `vdev` across all 12 registered module types.
- [x] `BENCH_EXCLUSIONS` documents every excluded bench type with its reason, and `test_conformance_gpio` gates GPIO types on `harness.unconnected`.
- [x] `hil.py affected` and `hil.py run --affected` pass unit and CLI checks.
- [x] `docs/adding-a-module.md`, `docs/development.md`, and `host/test/hil/README.md` are updated.
- [x] `gen`, `native`, `hil-unit`, and `host-win` pass with zero compiler warnings; physical bench conformance passed on COM3 (`20261208-100353-c2fb205`), verified by `hil.py review`, and logged in `plans/hardware-log.md`.
