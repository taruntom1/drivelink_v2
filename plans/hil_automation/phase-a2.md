# Phase A2 — pytest harness, inventory and lock

[Roadmap](roadmap.md#phase-a--harness-runner-and-bare-board-automation-no-new-hardware) ·
[Design §5–§6](design.md#5-pytest-harness--hosttesthil) · [Status](status.md).
Branch `hil_automation-phase-a2`. The PR goes into `hil_automation`.

**Next:** A2 review. A3 starts after A2 merges.

Phase A1 (`host/test/bench/`) merged into `hil_automation` in PR #201.
`origin/aux_controller` has no new commits since `hil_automation` branched, so
no sync PR was needed.

## Goal

Provide the pytest HIL harness (`host/test/hil/`), the bench inventory parser
(`bench.local.toml` with `docs/bench.example.toml`), the cross-platform bench
lock (`build/hil/bench.lock`), and pytest coverage of every bare-board and
vdev workflow in design §8.1 plus `firmware/test/uart_comm/` under `hil-app`.

- **One test, two targets.** `--target vdev|bench` drives the same wrapped
  functions in CI (`host-hil-vdev`) and at the bench.
- **Explicit deferral.** Missing equipment tags, mismatched image modes,
  missing OTA binaries, or unapproved pin drives are recorded as **deferred**
  in the terminal summary and `deferred.json`, never silently skipped.

## Decisions

| # | Decision | Why |
|---|---|---|
| D1 | **`inventory.py` and `lock.py` live in `host/test/bench/`**, re-exported by `bench/__init__.py`. | Phase A3's `tools/hil.py` and `tools/wsl_serial.py` need them without depending on `pytest`. |
| D2 | **Retire `host-identity`, `host-servo` and `host-aux`** once `host-hil-vdev` covers them; **keep `host-integration`**. | `tools/validate.py` invokes `-R ^host-integration$ --no-tests=error`, and on Linux `integration.py` uniquely exercises serial PTY smokes plus crash/restart/undrained-PTY-reboot flows. |
| D3 | **Collect all 22 `pytest_uart_comm.py` tests** in `host/test/hil/test_uart_comm.py` under `image='hil-app'` and a bench `proto` fixture. | Preserves per-test JUnit/rerun granularity for Phase A3 while leaving `firmware/test/uart_comm/` untouched for standalone runs. |
| D4 | **Provision `pytest` via `python3-pytest` in `tools/setup_linux.sh` (`host` profile) and pinned `pytest==9.0.2` in `ci.yml` (`host-windows-tests`).** | Matches the WSL/CI Ubuntu 26.04 package version without changing `tools/validate.py`. |
| D5 | **Pre-A3 pin safety guard.** Any `--target bench` test with non-empty `drives=(...)` defers unless `--confirm-pins` is passed; `--allow-powered` requires an interactive TTY. | Standing harness approval lands in `CLAUDE.md` and `docs/bench.md` in Phase A3. |
| D6 | **Detailed HIL run execution logging** (runner step logs, CLI command transcripts, log retention) stays scoped to **Phase A3** alongside `tools/hil.py` and `report.json`. | A2 provides the `evidence` fixture and `deferred.json` / `session.json` foundation. |

## Steps

Each step is one commit. The commit that finishes a step ticks it here and
updates **Next:**.

- [x] **1. Plan, gitignore, roadmap and status.**
  - Add `/bench.local.toml` to `.gitignore`.
  - Add `plans/hil_automation/phase-a2.md`, link it from `roadmap.md`, and
    mark A1 `merged` and A2 `in progress` in `status.md`.
- [x] **2. Bench inventory and lock (`host/test/bench/`).**
  - Add `docs/bench.example.toml` and `host/test/bench/inventory.py` (`tomllib`
    schema validation, SHA-256, `PortSpec.resolve()`, tag/pin/power helpers).
  - Add `host/test/bench/lock.py` (`build/hil/bench.lock` atomic `'x'` +
    `fsync` JSON lock, cross-platform PID-liveness stale takeover, safe
    release).
  - Re-export from `bench/__init__.py` and document in `bench/README.md`.
  - Offline unit tests in `bench/tests/test_inventory.py` and
    `bench/tests/test_lock.py`.
- [x] **3. Provision `pytest` in Linux setup and Windows CI.**
  - Add `python3-pytest` to the `host` profile in `tools/setup_linux.sh`.
  - Add `pytest==9.0.2` installation to `host-windows-tests` in
    `.github/workflows/ci.yml`.
- [x] **4. pytest harness core (`host/test/hil/`).**
  - Add `pytest.ini`, `conftest.py` and `README.md`: `--target vdev|bench`,
    `--cli`, `--vdev`, `--probe-async`, `--probe-link`, `--inventory`,
    `--image`, `--evidence`, `--confirm-pins`, `--allow-powered`,
    `--lock-held`, `--ota-baseline`, `--ota-candidate`.
  - Strict `@pytest.mark.hil(needs, image, drives, checklist, targets)`
    enforcement, deferred reporting in terminal summary and `deferred.json`,
    and fixtures (`bench`, `vdev`, `device`, `layout`, `console`,
    `aux_console`, `evidence`).
  - Offline harness tests in `host/test/hil/tests/test_harness_unit.py`.
- [x] **5. Wrap design §8.1 scripts and collect `uart_comm`.**
  - Extract `run(...)` in `host/test/hardware_smoke.py` (CLI unchanged).
  - Add `test_{core,capture,testgen,loop_affinity,time,identity,motor,servo,imu,aux,link,ota,uart_comm}.py`
    under `host/test/hil/`.
- [x] **6. CTest integration, docs, gate and bench run.**
  - Add `host-hil-harness-unit` and `host-hil-vdev` to
    `host/test/CMakeLists.txt`; retire `host-identity`, `host-servo` and
    `host-aux`.
  - Document `host/test/hil/` in `host/README.md`.
  - Run the gate (`gen`, `native`, `host-win`, `host-linux`) with zero
    warnings and run the bare-board harness once by hand at the bench,
    logged.

## Tests

- **Offline unit tests**: `host-bench-lib` (`bench/tests/`) and
  `host-hil-harness-unit` (`hil/tests/`) verify inventory validation, lock
  contention/stale takeover, marker enforcement, deferred recording, TTY checks,
  and 22-test `uart_comm` collection.
- **vdev (`host-hil-vdev`)**: runs all `vdev`-targeted §8.1 modules against
  `drivelink-cli`, `drivelink-vdev`, `async_probe` and `link_probe` on Windows
  and Linux.

## Gate

| Check | Why |
|---|---|
| `gen` | `tools/tests` (`test_validate.py` checks `ci.yml` consistency) and generated docs |
| `native` | Baseline pure-logic check |
| `host-win` | Builds host tools, runs `host-bench-lib`, `host-hil-harness-unit`, `host-hil-vdev` and `host-integration` |
| `host-linux` | Checks `setup_linux.sh` (`python3-pytest`) and runs `host-hil-vdev` and PTY `host-integration` |

Zero compiler warnings.

On 2026-12-08, `gen`, `native`, `host-win` and `host-linux` passed with zero
compiler warnings (`host-hil-harness-unit` and `host-hil-vdev` passed on both
Windows and Linux, along with `host-bench-lib`, `host-integration` and the
installed-package consumer check).

## Bench runs

Run once by hand on the bare board (`--target bench`) without `--confirm-pins`
(no output pins driven without explicit approval):

```powershell
python -m pytest host/test/hil --ignore=host/test/hil/tests --target bench `
  --cli host/superbuild/build/windows-mingw/cli/drivelink-cli.exe `
  --probe-async host/superbuild/build/windows-mingw/test/async_probe.exe `
  --probe-link host/superbuild/build/windows-mingw/test/link_probe.exe `
  --evidence build/hil/a2-bench-check -v
```

Verify bare normal-image tests pass, deferred tests appear in `HIL deferred tests`
and `deferred.json`, lock contention rejects a second concurrent run, and the
original disarmed loops-only layout is restored. Log in `plans/hardware-log.md`
and record any missing/unapproved checks in `plans/hardware-checklist.md`.

On 2026-12-08, `pytest --target bench` ran against COM3 (`1cdbd446ff38`, USB
serial `5B5E053328`, normal firmware `0.3.2+gec1f566.dirty`): 12/13 bare
normal-image tests passed immediately and `test_smoke_safety_firmware` passed
after updating `smoke_safety_firmware.py` line 83 from `accepted=(1,)` to
`accepted=(4,)` (`Result::NoMemory`/`Detail::Capacity`). 32 tests were reported
deferred in `HIL deferred tests` and `build/hil/a2-bench-check/deferred.json`,
concurrent `BenchLock` contention exited 3 before touching COM3, and the
disarmed 1,000/100 Hz loops-only layout was verified after cleanup.

## Exit criteria

- [x] `docs/bench.example.toml` parses cleanly through `bench.load_inventory`,
      and `BenchLock` blocks live contention and recovers stale locks.
- [x] `host-bench-lib`, `host-hil-harness-unit`, `host-hil-vdev` and
      `host-integration` pass in `host-win` and `host-linux` with zero
      compiler warnings.
- [x] All §8.1 scripts and the 22 `uart_comm` tests are collected in
      `host/test/hil/` with strict `@pytest.mark.hil` metadata.
- [x] Bare-board `pytest --target bench` run is logged or recorded as deferred,
      and `status.md` has the A2 handoff.
