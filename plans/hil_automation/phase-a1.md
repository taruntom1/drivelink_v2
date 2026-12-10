# Phase A1 — Bench library

[Roadmap](roadmap.md#phase-a--harness-runner-and-bare-board-automation-no-new-hardware) ·
[Design §4](design.md#4-bench-library--hosttestbench) · [Status](status.md).
Branch `hil_automation-phase-a1`. The PR goes into `hil_automation`.

**Next:** A1 review. A2 starts after A1 merges.

The planning PR (#200) merged into `hil_automation`. The A1 branch
incorporates that merge and retains the published planning commit.

## Goal

The bench and vdev scripts in `host/test/` share one library,
`host/test/bench/`, instead of private copies of the CLI wrapper, the
reconnect loop, snapshot/restore, console capture, the stack parser,
`wait` and the vdev launcher.

- **No user-visible change.** Every script keeps its command line, its
  output and its pass criteria. A2's pytest harness and A3's runner are
  built on this library.
- **Size.** About 900 lines of library code and 600 lines of unit tests.
  The moved scripts shrink. Well under the 4000-line split threshold, so
  this is one PR.

## Decisions

Claude proposed these while planning. Confirm or change them in review.

| # | Decision | Why |
|---|---|---|
| D1 | **One restore.** It is built on `aux_bus_bench.restore_layout`, which reconciles pending state before SAVE and handles safe mode and the recovery record. `motor_smoke.restore` and the inline restores in `hardware_smoke` and `imu_smoke` become calls to it. The recovery record is required for a `serial://` endpoint and optional for vdev. | Five variants become one, and the most careful variant wins. The vdev CTests prove it on every host run. |
| D2 | **One CLI policy.** The default timeout is 30 s, and a command can give its own (OTA writes, `time-sync`). Output is decoded as **UTF-8**, as `identity_smoke` already does. `text=True` uses the Windows ANSI code page and would garble a Unicode device name. `retryable_rejection` is unchanged. | The current timeouts (20, 25, 30, 60, 360 s) are accidents. UTF-8 is a latent bug fix with no wire effect. |
| D3 | **One reconnect.** `Device.connect(timeout=20)` polls `info`. It treats exit codes 3 and 4, and exit 6 with "device reboot during request", as transient (as `integration.py` does), and anything else fails at once. `reboot(save=True)` never resends REBOOT. `ota_smoke`'s readiness probe becomes `connect(probe='ota-status')`. | It keeps integration's careful rule and OTA's "never reissue REBOOT" rule. |
| D4 | **The library's unit tests use `unittest`**, run by a new CTest `host-bench-lib`. pytest arrives in A2. | It adds no dependency to `host-win` or `host-linux` in A1. |
| D5 | **No CI workflow change in A1.** PRs into `hil_automation` keep running every job. Extending the aux path filter to `hil_automation` is decided in A3, where `validate.py` changes anyway. | A CI change would force a `full` local gate on A1. |
| D6 | **Compatibility re-exports.** `motor_smoke` re-exports `Device`, `retryable_rejection`, `preflight` and `restore`. `aux_bus_bench` re-exports `restore_layout`, `save_recovery` and `recovery_instruction`. `aux_smoke` re-exports `wait`. They stay until every importer has moved. The last step removes whichever re-exports no file uses. | Scripts move one at a time and keep passing in between. |
| D7 | **Not in A1:** `ros_*_check.py` (its own `Proc` framework through the agent), `deploy_check.py` and `installed_*`/`apt_repo_smoke.py` (package smokes with their own `sh`/`Fail`), the CLI proxy probes (`cli_replay`, `*_cli_failure`, `cli_golden`), and `firmware/test/uart_comm/` (raw pyserial; it joins the harness in A2). | Different plumbing. Moving them would add size without removing duplication. |

## Library — `host/test/bench/`

`host/test/` scripts run with their own directory on `sys.path`, so
`from bench import …` needs no install. `tools/tests` adds `host/test`
to `sys.path`, as `test_host_retry.py` already does.

| Module | API | From |
|---|---|---|
| `__init__.py` | Re-exports the public names below | — |
| `cli.py` | `Device(cli_path, endpoint)`: `__call__(*cmd, code=0, timeout=None)`, `frames(cmd, count)`, `refused(*cmd)`, `connect(timeout=20, probe='info')`, `reboot(save=True)`; `retryable_rejection(cmd, result)`; `run_json(cli_path, endpoint, *cmd, timeout)` for multi-envelope commands such as `time-sync`; `CliError(AssertionError)` carrying the command, exit code, envelope and stderr tail | `motor_smoke.Device`, `ota_smoke.Cli`, `hardware_smoke.cli`, `identity_smoke.command`, `integration.cli`, `time_smoke` |
| `endpoints.py` | `as_endpoint(port_or_endpoint)` (`COM3` → `serial://COM3`, URLs unchanged); `is_serial`, `is_vdev(info)` (the `-vdev` marker); `find_port(usb_serial)` through `serial.tools.list_ports` (A2's inventory uses it) | `hardware_smoke --port`, `capture_smoke`, `aux_bus_bench` checks |
| `wait.py` | `wait_until(predicate, what, timeout=5.0, interval=.05)` returns the truthy value or raises `AssertionError(('timed out waiting for', what))` | `aux_smoke.wait`, `capture_smoke.wait_recorded`, `imu_smoke.wait_dirty`, `identity_smoke.dirty` |
| `vdev.py` | `Vdev(path, *extra, state=None)`, a context manager: starts with `--port 0 --state <dir>` and reads `READY <endpoint>`. Carries stderr on failure. `restart(*extra)` keeps the state dir. `endpoint` property | `integration.start/kill`, `aux_smoke`, `identity_smoke`, `servo_smoke` |
| `layout.py` | `Snapshot` (dataclass: `device_id`, `instances`, `refs`, `values`, `temporary`, `pending_refs`; `to_json`/`from_json`); `preflight(device, *, extra_refs=(), stall_ms=0)` returns `(info, Snapshot)` with the present checks; `restore(device, snapshot, *, allow_safe_mode=False)` (D1); `require_saved_layout`; `save_recovery(path, snapshot)` (`'x'` mode, fsync); `recovery_instruction(script, device, path)`; `layout_keys` | `aux_bus_bench`, `motor_smoke.preflight/restore`, `aux_hil_bench.saved_layout` |
| `console.py` | `open_console(port, baud=115200)` with DTR/RTS inactive before open; `capture(port, *, seconds=None, stop=None, path=None)` returns the text and, given a path, streams to it (`'xb'`) | `loop_affinity_smoke.observe_console`, `aux_hil_bench.capture_console` |
| `stacks.py` | `parse(text)` returns the minimum free bytes per task over every mark; `require_free(stacks, names, min_free=1024)` raises with the missing and low tasks; `STACK_MIN = 1024` | both regex copies; `aux_hil_bench.parse_main_stacks` |
| `evidence.py` | `write_json(path, data)` (temp then replace), `read_json(path)`. A3 adds the report schema here | `aux_hil_bench.write_json/read_json` |

The package README (`host/test/bench/README.md`) gives each module's
contract and rules: never retry a mutation; timing comes from device
data; restore before raising; the recovery record is kept on failure.

## Steps

Each step is one commit. The commit that finishes a step ticks it here and
updates **Next:**.

- [x] **1. Skeleton and `cli.py`.**
  - Create `bench/__init__.py`, `cli.py` and `endpoints.py`.
  - `motor_smoke.py` re-exports `Device` and `retryable_rejection`.
  - `tools/tests/test_host_retry.py` patches `bench.cli` instead of
    `motor_smoke`, and its cases stay the same.
  - New tests in `host/test/bench/tests/test_cli.py`:
    - retry on a no-effect rejection only,
    - a timeout is uncertain,
    - UTF-8 decoding,
    - per-call timeout,
    - `connect` transient against fatal,
    - `reboot` never resends REBOOT,
    - `frames` parses NDJSON.

    `test_endpoints.py` covers `as_endpoint` and `find_port` with a fake
    `comports`.
  - Add the CTest `host-bench-lib`:
    `python -m unittest discover -s bench/tests -t .`, run from
    `host/test`, with a 30 s timeout.
- [x] **2. `wait.py` and `vdev.py`.**
  - Move `integration.py`, `aux_smoke.py`, `identity_smoke.py` and
    `servo_smoke.py` onto `Vdev`, `wait_until` and `Device`.
    `integration.py` keeps its restart sequence through `Vdev.restart`.
  - `aux_smoke` re-exports `wait`.
  - Tests: `wait_until` returns the value and times out with its label.
    `Vdev` with a fake executable (a small Python script that prints
    `READY tcp://…`) covers start, a bad READY line with stderr in the
    error, restart reusing the state, and kill on exit.
- [x] **3. `layout.py`.**
  - Move `restore_layout`, `require_saved_layout`, `save_recovery`,
    `recovery_instruction` and `layout_keys` from `aux_bus_bench`, and
    `preflight` from `motor_smoke`, onto `Snapshot`.
  - `motor_smoke.restore` becomes a thin wrapper over `layout.restore`.
    It removes the created instances by label through `temporary`, as
    D1 describes.
  - `aux_bus_bench` and `aux_hil_bench.saved_layout` use `layout`
    directly.
  - Move `test_aux_bus_bench.py`'s recovery cases to
    `bench/tests/test_layout.py`, driven by the same `BenchCli` fake,
    which moves to `bench/tests/fakes.py` and is re-imported by both old
    test files. The cases cover safe mode, offline, an uncertain
    removal, an unexpected layout and a recovery record that already
    exists.
  - New cases:
    - a vdev endpoint without a record,
    - `extra_refs` restored,
    - a snapshot JSON round trip.
- [x] **4. `console.py` and `stacks.py`.**
  - `loop_affinity_smoke.observe_console` and
    `aux_hil_bench.capture_console`/`parse_main_stacks` use them. The
    affinity parsing stays in `loop_affinity_smoke`.
  - Tests:
    - `parse` keeps the minimum over repeated marks and ignores noise
      lines.
    - `require_free` names the missing and low tasks.
    - `capture` with a fake `serial.Serial` sets DTR/RTS before `open`,
      streams to the path and stops on the event or the deadline.
- [x] **5. Remaining scripts.**
  - `hardware_smoke` (`--port` kept through `as_endpoint`; its inline
    restore uses `layout.restore`, with `0:0:3` as `extra_refs`).
  - `capture_smoke`, `testgen_smoke` and `imu_smoke`. The calibration
    refs disappear with the temporary IMU instance. `wait_dirty` uses
    `wait_until`.
  - `time_smoke` (`run_json` with `duration + 30`).
  - `ota_smoke` (`Device` with a 360 s per-call timeout on OTA writes,
    and `connect(probe='ota-status')`).
  - `loop_affinity_smoke` (`layout.restore`).
  - `evidence.write_json/read_json` replaces `aux_hil_bench`'s copies.
- [x] **6. Clean-up and docs.**
  - Drop the re-exports that no file imports any more (D6).
  - Write `host/test/bench/README.md`.
  - `host/README.md` gets one paragraph on the library and the rule that
    new smoke scripts use it.
  - Run the gate and the bench runs below, and log them.
  - Write the status handoff note and the notes for A2.

## Tests

- **Unit**, offline in `host-bench-lib`: listed with each step.
  `test_aux_bus_bench.py`, `test_aux_hil_bench.py` and
  `tools/tests/test_host_retry.py` keep passing. They prove that the
  aux bench behaviour and the retry rule are unchanged.
- **vdev**, unchanged CTests that now run through the library:
  `host-integration` (loop_affinity, imu, capture, testgen,
  `ota_smoke.simulated`, time, motor with stall), `host-identity`,
  `host-servo` and `host-aux`. They are the regression net for D1–D3 on
  every host build, on Windows and Linux.

## Gate

| Check | Why |
|---|---|
| `gen` | `tools/tests` (`test_host_retry`) and the generated docs |
| `native` | Always, except for docs-only changes |
| `host-win` | `host/test` scripts, the new CTest, every vdev CTest |
| `host-linux` | Serial and PTY code (`console.py`, `endpoints.py`) and Linux integration (motor stall over a PTY) |

The `agent`, `ros` and package checks are untouched (D7), so they are left
to CI. Zero compiler warnings.

On 2026-12-08, `gen`, `native`, `host-win` and `host-linux` passed.
Each host gate passed 22 CTests in the parallel suite, the separate
`host-integration` CTest and the installed-package consumer check. The
builds emitted zero compiler warnings. The existing Qt QML configuration
warnings appeared during CMake configure.

## Bench runs

These are run once by hand after step 5, on the bare board, and logged.
They check that the moved scripts behave as before. No firmware changes,
so these confirm the library rather than the device.

| Run | Drives pins? |
|---|---|
| `hardware_smoke --port COM3` | No (mocks) |
| `capture_smoke --endpoint serial://COM3 --expect-psram` | No |
| `testgen_smoke --endpoint serial://COM3 --loop-rate 1000` | No |
| `imu_smoke --modules real --missing-sensor --sda 8 --scl 9` | I2C pins 8/9 briefly. **Ask first** |
| `loop_affinity_smoke --console COM4` | No |
| `time_smoke --endpoint serial://COM3` | No |
| `identity_smoke --endpoint serial://COM3 --probe <async_probe>` | No |
| `motor_smoke` (mock) | No |
| `aux_bus_bench --confirm-bare-board` | SPI 10–13, I2C 4/5, BOOT0 14/15. **Ask first** |
| `aux_hil_bench --case bare` | As above. **Ask first** |
| `ota_smoke` | Flashes. **Ask first**. Deferred if no candidate image is built |

The present bench rule applies: ask before driving output pins. Each run
must end with the original layout and the normal firmware. A board that
is missing or doesn't answer makes these runs deferred, recorded in the
[hardware checklist](../hardware-checklist.md), and does not block the PR.

COM3 responded on the bench retry. The CLI, capture, test generator,
identity, mock motor and three-minute clock checks passed. Loop placement
passed over COM3. A later COM4 capture verified the stack margin for the
eight baseline tasks. The stack check with temporary loops remains deferred
because COM3 timed out during that follow-up. The physical IMU, aux and OTA
runs remain deferred by operator choice. See the
[checklist](../hardware-checklist.md#hil-phase-a1-bare-board-regression) and
[hardware log](../hardware-log.md).

## Exit criteria

- [x] Every script in step 5's list and steps 2–4 uses `bench`. Nothing
      in `host/test/` outside `bench/` defines its own CLI subprocess
      wrapper, reconnect loop, vdev launcher or stack regex. D7's files
      are excluded.
- [x] `host-bench-lib` and the existing CTests selected by `host-win` and
      `host-linux` pass, with zero compiler warnings.
- [x] The bench runs above pass and are logged, or are recorded as
      deferred.
- [x] `host/test/bench/README.md` and `host/README.md` are updated, and
      status has the A1 handoff.
