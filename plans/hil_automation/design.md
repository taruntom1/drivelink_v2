# HIL automation — Design

[Roadmap](roadmap.md) · [Status](status.md). Feature branch `hil_automation`,
cut from `aux_controller` on 2026-12-07, promoted to `main` with
`aux_controller` on 2026-12-10.

The goal is to run every hardware check that needs no powered motor
unattended: with one command, every night, and with structured evidence
that drafts the hardware log row. A new module's bench test should be
about 50 lines with no new plumbing. Powered motion, a real IMU's
calibration, the Pi and the robot on the floor stay manual (§10).

---

## 1. Where we start

Measured on `aux_controller` at `d4b85be`.

- **Scripts.** About 20 bench scripts:
  - `host/test/*_smoke.py`, `aux_bus_bench.py`, `aux_hil_bench.py`,
    `ros_*_check.py` and `deploy_check.py`, which drive `drivelink-cli`, one
    process per command.
  - `firmware/test/uart_comm/`, raw pyserial. Its pytest suite needs the
    HIL app flashed.

  A person runs them one at a time on COM3 (protocol), COM4 (console) and
  COM5 (aux console). `aux_hil_bench.py` alone has 19 operator
  `checkpoint()` prompts.
- **No automation.** `tools/validate.py` never opens a port, and its report
  always says `hardware_status: not_run`. CI uses only GitHub-hosted
  runners and builds the HIL app without running it.
- **Duplicated plumbing.** One person running the scripts by hand never
  forced them to share code:
  - 9 CLI wrappers, with timeouts of 20, 25, 30, 60 or 360 s.
  - 6 reconnect loops.
  - 5 snapshot/restore variants. The most robust is
    `aux_bus_bench.restore_layout`, which keeps a recovery file.
  - 2 console captures, each with its own copy of the stack-mark regex.
  - `--port` in some scripts and `--endpoint` in others.
  - Reports in some scripts and not in others.

  `motor_smoke.py`'s `Device`, `preflight` and `restore` act as the shared
  library.
- **No electrical loopback.** Floating pins are only checked as "count = 0".
  Frequency and pulse width are read off a scope by hand (`motor_smoke.py`
  `--freq-check`, checklist S5-2), and the waveform numbers are typed into
  `wave.json`.
- **Hand-kept records.** `plans/hardware-log.md` has 125 prose rows written
  by hand. `plans/hardware-checklist.md` has about 24 deferred checks plus
  13 deferred aux rows.
- **Already working on vdev.** Many scripts take `--endpoint` and already
  run on vdev in CTest: `integration.py`, `host-identity`, `host-servo` and
  `host-aux`. The same test code reaching both targets is the base this
  design builds on.

## 2. Principles

1. **One test, two targets.** A HIL test runs against vdev in CI and against
   the board on the bench (`--target vdev|bench`). The bench path can't rot
   unnoticed, and most of a new test is debugged without hardware.
2. **The device describes itself.** Tests find types, items, ids and limits
   in the descriptor (host rules). They hard-code only what the test is
   about.
3. **Timing comes from devices.** Never time anything with host clocks over
   the CH343 (`docs/bench.md`, "Status backlog"). Use device timestamps and
   counters, or fixture edge timestamps.
4. **Always restore, with a record.** Every run snapshots the layout and
   settings to an on-disk recovery record before the first change. It
   restores and verifies at the end, and prints the recovery command if the
   restore fails. The runner always flashes the normal image back and checks
   that bench commands are refused.
5. **Evidence first.** Every run writes one report with the same schema. The
   log row, the PR's bench section and the checklist status come from it.
6. **Safety rules don't move silently.** The only rule change is the
   standing harness approval (§9). It is written into `CLAUDE.md` and
   `docs/bench.md` in the PR that implements it. Powered runs ask every
   time.
7. **Use what is there.** Build on `motor_smoke.Device`,
   `aux_bus_bench.restore_layout` and `save_recovery`,
   `loop_affinity_smoke.observe_console`, `tools/bench_fw.py`,
   `tools/wsl_serial.py` and `validate.py`'s `Step` and `idf_env`. Don't
   write them a second time.

## 3. Architecture

```
            tools/hil.py  (runner: lock, preflight, images, suites, rerun, report, log)
                 │
                 ▼
        pytest  host/test/hil/  (markers, fixtures, --target vdev|bench)
                 │
                 ▼
        host/test/bench/  (library)
   cli · endpoints · vdev · layout · console · stacks · wait · evidence · fixture
        │               │                  │                     │
        ▼               ▼                  ▼                     ▼
  drivelink-cli     drivelink-vdev    COM4 / COM5 consoles   RP2350 fixture (USB CDC)
  serial://COMx                                              harness ⇄ DriveLink pins
        │                                                         │
        └──────────────────── DriveLink (COM3) ◄──────────────────┘
                              aux S3 devkit (COM5) ◄── aux bus harness
```

`bench.local.toml` (§6) tells the runner and the fixtures what is on this
bench: boards, ports, harness and equipment.

## 4. Bench library — `host/test/bench/`

This is a Python package next to the scripts. A script in `host/test/` runs
with its own directory on `sys.path`, so `from bench import …` works with no
install.

| Module | Contents | Built from |
|---|---|---|
| `cli.py` | `Device(cli, endpoint)` with UTF-8 JSON/NDJSON, a 30 s subprocess timeout and per-command overrides. `retryable_rejection` handles explicit no-effect rejections. The 20 s readiness poll repeats only reads after REBOOT | `motor_smoke.Device`, `integration.cli` |
| `endpoints.py` | Normalize endpoints, recognize serial and vdev, and resolve USB serial numbers through pyserial `list_ports`. A2 maps inventory roles to ports | new |
| `vdev.py` | Start vdev (`--port 0 --state <tmp>`), read `READY`, stop it; a context manager | `integration.py`, `aux_smoke`, `identity_smoke` |
| `layout.py` | `Snapshot` stores the device ID, original instances and values, temporary labels and pending refs. `preserve_layout()` writes a recovery record for physical serial before mutation and calls `restore()` to reconcile and verify cleanup | `aux_bus_bench`, `motor_smoke.preflight` |
| `console.py` | Console capture with DTR/RTS inactive before opening. Returns decoded text and optionally streams the raw bytes to an exclusive log file | `loop_affinity_smoke.observe_console`, `aux_hil_bench.capture_console` |
| `stacks.py` | Stack-mark parser and the stack gate (§7.3) | both regex copies |
| `wait.py` | `wait_until(predicate, what, timeout)` | `aux_smoke.wait` and five others |
| `evidence.py` | Run directory, report writer (§7.1), file registration | `aux_hil_bench` report |
| `fixture.py` | Fixture client (Phase C) | new |

The smoke scripts keep their command lines and import shared helpers from
`bench`. The unit tests use a fake CLI.

## 5. pytest harness — `host/test/hil/`

- **Options.**
  - `--target vdev|bench`.
  - `--cli` and `--vdev` (vdev only).
  - `--inventory` (bench only; default `bench.local.toml` at the repo root).
  - `--evidence <dir>`.
  - `--allow-powered`: never set by the runner on its own; asked at an
    interactive terminal.
- **Marker.** Every test carries one:

  ```python
  @pytest.mark.hil(needs=('bare',), image='normal', drives=('pwm', 'dir'),
                   checklist=('S5-2',), targets=('vdev', 'bench'))
  ```

  - `needs` names equipment tags: `bare`, `console`, `aux-pair`, `fixture`,
    `imu`, `motor`, `servo`. The inventory provides the tags. A test whose
    tags are missing is reported as **deferred** with the missing tag, not
    skipped silently.
  - `image` is `normal`, `bench`, `hil-app` or `aux-spi`/`aux-i2c` for the
    aux.
  - `drives` names the pin roles the test drives (§9).
  - `checklist` names the checklist IDs this test can satisfy.
  - `targets` restricts where the test runs.
- **Fixtures.**

  | Fixture | Scope | What it gives |
  |---|---|---|
  | `bench` | session | The inventory, or a vdev stand-in |
  | `device` | session | A connected `Device` after preflight |
  | `layout` | function | Snapshot with a recovery record; restore and verify in teardown |
  | `console` | function | COM4 capture |
  | `aux_console` | function | COM5 capture |
  | `vdev` | module | A started vdev |
  | `fixture` | session | The fixture client after self-qualification (Phase C) |
  | `evidence` | function | Directory and metrics recorder |

- **Existing scripts.** In the first step, a test calls the script's
  `run()`-style function with a library `Device`, so nothing is rewritten
  twice. Scripts become thin command-line wrappers over the same functions.
  `firmware/test/uart_comm/` (already pytest) is collected under the
  `hil-app` image.
- **CTest.** A `host-hil-vdev` test runs the harness with `--target vdev` in
  `host-win` and `host-linux`. It replaces the separate vdev CTests as their
  scripts move over. pytest must be present in CI and in
  `tools/setup_linux.sh`; Phase A1 checks this.

## 6. Bench inventory and lock

`bench.local.toml` sits at the repo root and is gitignored.
`docs/bench.example.toml` is committed and checked by a unit test.

```toml
[bench]
name = "desk-1"

[boards.main]            # DriveLink
device_id = "…"          # as `info` reports it; preflight refuses another board
protocol = { usb_serial = "5A7B…", role = "main" }   # CH343 → COMx
console  = { usb_serial = "…", role = "main-console" }   # native USB

[boards.aux]             # second S3 devkit
console = { usb_serial = "…", role = "aux-console" }
images = ["aux-spi", "aux-i2c"]

[harness]
revision = "v1"          # §8.6 pinout; "none" for a bare board
unconnected = [1, 2, 39, 40, 41, 42, 47]   # declared bare: safe to drive unloaded
[harness.roles]          # role → DriveLink GPIO, when wired to the fixture
pwm = 39
dir = 40

[equipment]
tags = ["bare", "console", "aux-pair"]     # + "fixture", "imu", "motor" …
driver_supply = false    # must be false for any unattended run
motor = false

[fixture]
usb_serial = "E661…"
```

- **Lock.** The primary Git checkout’s `build/hil/bench.lock` is shared
  across its worktrees. Separate clones can set the same absolute
  `DRIVELINK_BENCH_LOCK`. The lock records PID, host, command and start
  time. A3 records stale-owner takeover, guards WSL lending through detach,
  and reports contention before GUI bench tests open the port.

## 7. Runner — `tools/hil.py`

```
hil.py run [--suite bare|bare-bench|aux-pair|fixture|nightly] [--only EXPR]
hil.py status            # inventory, ports present, boards answering, lock, last run
hil.py lock | unlock     # show the owner or clear a provably stale lock
hil.py review RUN        # validate run evidence offline\nhil.py recover RUN       # verify and complete a recorded normal-image restore
hil.py log RUN [--write] # draft the hardware-log row
```

A run goes through these steps:

1. **Lock and inventory.** Take the lock and load the inventory. Refuse if
   `driver_supply` or `motor` is true and `--allow-powered` was not given
   at an interactive terminal.
2. **Preflight per board.** The port is present, `info` answers, the
   `device_id` matches, the board is disarmed, nothing is pending and it is
   not in safe mode.
3. **Images.** Build through `bench_fw.py`, including its `hil-app`
   mode. A3 writes only the verified active slot over the production partition
   table. Skip flashing when the running ELF SHA matches. The standalone
   UART app is verified by the ROM writer and a UART readiness ping.
4. **Run pytest** per image group, with JUnit XML and the evidence
   directory.
5. **Rerun.** A failed test runs once more on its own, following
   `docs/bench.md` ("rerun once before suspecting the firmware"). The
   report keeps both results. "Pass after rerun" is its own verdict and is
   counted.
6. **Restore.** Flash `normal` and check that `bench-crash` is refused,
   with the same result the hardware log records after every restore. Restore the aux devkit's
   recorded image. Verify that every board is disarmed.
7. **Report** (§7.1), unlock, and exit with 0 (pass), 1 (fail), 2
   (pending or deferred only) or 3 (harness error).

**Suites** are marker expressions over `needs` and `image`:

| Suite | Contents |
|---|---|
| `bare` | Tests that need only `bare`/`console` on the normal image |
| `bare-bench` | `bare` plus the `bench` image tests (stall, crash, safe mode) |
| `aux-pair` | Tests that need both devkits; deferred in A3 |
| `fixture` | Tests that need the fixture; deferred in A3 |
| `nightly` | A3 main-board cases, including the UART HIL app |

**Affected selection.** A table in `hil.py` maps path prefixes to a suite
and `-k` terms, and the first match wins. For example,
`firmware/components/mod_servo` runs the servo tests plus the core smoke.
The core components, `protocol/`, the harness, the runner and `bench_fw.py`
run all of `bare-bench`, and `uart_comm` runs all of `nightly`. A smoke script
under `host/test/` runs the tests that import it. Docs (`*.md`), native tests
and harness unit tests select nothing. A change under `firmware/` or
`host/test/` that the table doesn't cover selects all of `bare`.

`--affected BASE` uses `validate.py`'s git diff helper with `--no-renames`.
When nothing is selected, `run --affected` prints the reason and exits 0
without a run folder, so nothing is logged. A git error exits 3: pass
`--suite` instead. Aux paths add a note that their aux cases wait for the
aux-pair suite.

### 7.1 Report — `build/hil/<run-id>/report.json`

`<run-id>` is `YYYYMMDD-HHMMSS-<sha7>`. The run folder sits beside the
shared lock, in the primary checkout, so it outlives the worktree that ran it.

```json
{
  "schema": 1,
  "run": {"id": "…", "git": {"sha": "…", "dirty": false, "branch": "…"}, "suite": "bare", "started": "…", "ended": "…"},
  "bench": {"name": "desk-1", "inventory_sha": "…", "harness": "v1", "tags": ["bare", "console"]},
  "boards": {"main": {"device_id": "…", "port": "COM3", "images": [{"mode": "normal", "elf_sha": "…", "version": "…"}]}},
  "tests": [{"id": "hil/test_core.py::test_smoke", "verdict": "pass", "rerun": false,
             "duration_s": 12.3, "metrics": {}, "evidence": ["…"], "checklist": []}],
  "stacks": {"main": {"core_cfg": 2632}},
  "restore": {"image": "normal", "bench_refused": true, "disarmed": true, "layout_verified": true},
  "verdict": "pass"
}
```

Verdicts:

- `pass`, `fail`
- `pass-after-rerun`
- `pending`: evidence waits for review, such as an external waveform.
- `deferred`: equipment is missing, and the missing tags are named.
- `error`: the harness itself failed.

### 7.2 Log and checklist

- `hil.py log RUN` drafts the `hardware-log.md` row in its present format:
  date, step, what ran (suite, build SHA and ELF hash, ports, board), the
  result (counts, numbers, stack marks, restore state) and the evidence
  path. `--write` inserts it at the top of the table. The prose a person
  adds goes in a `note` field.
- **Checklist IDs.** Each checklist entry keeps its markdown and gains a
  stable ID if it lacks one, plus an `Automated by:` line that names the
  test. A run prints the deferred checks it satisfied. The checklist stays
  markdown: a YAML source rendered to markdown would add a generator for no
  gain.

### 7.3 Stack gate

`stacks.py` reads the COM4 marks during console-enabled tests. It fails a
run when any task has 1024 bytes free or fewer (the `docs/bench.md` rule).
It also fails when a task drops more than 256 bytes below its entry in
`host/test/hil/stack_baseline.json`. The baseline holds the minimum free
bytes per task, by image, and is changed deliberately in a PR that says
why.

## 8. Tests the automation unlocks

### 8.1 Bare-board suite (Phase A)

These scripts and smokes move into the harness, each with its present pass
criteria:

- `hardware_smoke`
- `smoke_protocol_firmware`, `smoke_core_firmware`, `smoke_safety_firmware`
  (`--bench`, `--wdt`) and `smoke_sources_firmware`
- `capture_smoke` and `testgen_smoke` (mock)
- `loop_affinity_smoke` with the console
- `time_smoke`
- `identity_smoke`
- `motor_smoke` (mock, `--no-motor`, `--pool-check`, `--stall` on the bench
  image)
- `servo_smoke --no-servo`
- `imu_smoke --missing-sensor`
- `aux_bus_bench`
- the `link_probe` rate trial (no pin change)
- `ota_smoke` (baseline and candidate)
- the `pytest_uart_comm` suite on the HIL app

### 8.2 Descriptor-driven conformance

One generic test works through every type in `types` that the bench can
host:

1. Add it on a fitting loop.
2. Set each item to its default, minimum and maximum from the descriptor.
   A refused value must come back with the documented result.
3. Save and reboot.
4. Read everything back.
5. Run its 0-arg actions as `ACTION_POLICY` classifies them.
6. Remove it and verify the restore.

On vdev it covers every registered type. On the bench, types with pins take
them from the inventory's `unconnected` list (§9), and types that need a
peer, such as `link.aux` without its bus, are listed with a reason.

The run makes every type count:
- **Registration.** `types` lists the whole `kTypeTable`, and registration
  only shows at `add`. `EXPECTED_UNREGISTERED` lists the types each target
  doesn't register. Any other `UnknownType`, or a listed type that now
  registers, fails the accounting check.
- **Accounting.** Every hostable type must be tested, excluded,
  unregistered, short of pins, or not selected by the mode, and only one of
  these. The GPIO test defers when any type is short of pins, so a pass
  means every local GPIO type ran.
- **Actions.** Each 0-arg, no-blob action has an `ACTION_POLICY` entry:
  run it, accepting Ok plus the refusals it lists, or skip it with a
  reason. An unclassified action fails before any change. Actions with
  arguments or a blob are never run.
- **Recovery record.** All instances are planned before any change, so
  the recovery record names every instance the run may add.

A new module still needs no test code, only these table entries.
`docs/adding-a-module.md` gains a step: check that the conformance run
covers it, and add a dedicated HIL test when behaviour needs more than this.

### 8.3 Fixture tests (Phases C–E)

| Capability | Tests |
|---|---|
| Edge timestamps | PWM frequency and duty sweep across the six MCPWM operators (Runtime settings 3, `--freq-check`); servo pulse width and period (S5-2); time from DISARM or the watchdog to safe outputs; DIR held until a full zero-duty period (reversal rule) |
| GPIO read and drive | Enable and force lines, interlocks |
| Quadrature out | Count, direction, velocity estimate against a known rate, overflow, glitch rejection, filter |
| Plant emulator | Closed-loop velocity and position tracking, testgen step and chirp, Tune and plant identification against a known plant, `--stall` with physical effect visible (the encoder stops) |
| I2C target (BNO055) | IMU signals and scaling (#136), missing and late sensor, NACK, clock stretch, held lines, calibration save and restore |
| UART endpoint | Runtime settings 5b real pin-change trial |
| Aux bus tap and faults | Phase 12 digital fixture rows |

## 9. Safety model: standing harness approval

**Rule change**, approved in principle by the user on 2026-12-07. It is
written into the root `CLAUDE.md` ("Hardware checks") and `docs/bench.md` in
Phase A3. Until then, the present rule applies: ask before driving output
pins.

An automated run (`tools/hil.py`, manual or nightly) may drive a DriveLink or
aux output pin without asking when all of these hold:

1. During A3 the GPIO must be explicitly listed in `harness.unconnected`.
   Tests resolve GPIO roles and eligible pool pins from inventory. Wired
   `harness.roles` become eligible when Phase C qualifies the harness.
2. The inventory declares `driver_supply = false` and `motor = false`
   and declares no attached motor, servo or IMU.
3. Preflight passed: the right board by `device_id`, disarmed, nothing
   pending, the lock held.
4. Teardown restores the layout, the normal image and the disarmed state.
   On any failure the report records whether that was verified.

Anything else asks per run, as today: a test that needs `motor` or `servo`
power, a pin outside the inventory, or a JTAG write. Powered tests need
`--allow-powered` at an interactive terminal, so the nightly job can never
run them. The fixture drives DriveLink's EN and GPIO0 only open-drain (it
pulls low or releases), so it can't fight the devkit's own reset circuit.

## 10. What stays manual

- Powered motor and encoder checks: F5a/F5b with a motor, H2e Tune on a
  motor, the Phase 12 powered gate.
- A real BNO055's full 3/3/3/3 calibration (F6).
- The servo with its supply (S5-3).
- The Pi 5, its UART wiring and the packages (H3b-2, H3c, H3d, F8).
- ROS on stands and on the floor (H4a–H4d).
- The 400 kHz aux I2C retest with external pull-ups, until the fixture
  harness carries pull-ups.

The runner can still run a manual check's preflight and evidence steps
with `--allow-powered`, and the report is the same.

## 11. Electrical loopback — decision

With a programmable fixture, loopback becomes the **fixed harness between
DriveLink and the fixture**. DriveLink's outputs go to fixture inputs, and
fixture outputs (quadrature, I2C target, faults) go to DriveLink's inputs.
Self-loops on DriveLink alone, an output jumpered to one of its own inputs,
are **not built**. Two reasons:

- They need a bench-only probe opcode to read the input, which is a wire
  change.
- They measure less than the fixture does: no sub-microsecond timestamps,
  no quadrature with known phase, no protocol emulation.

Two passive loops remain:

1. **The fixture's self-qualification loop.** Some fixture outputs are
   jumpered to its own inputs. Before every fixture run, the fixture
   measures its own generated PWM and quadrature and fails if the error
   exceeds its stated resolution. Phase 12 already asks for this ("verify
   the fixture's timing and clean pass-through").
2. **The S3↔S3 aux bus harness** (Phase 7). It stays. Phase E has the
   fixture tap or sit between the boards on it.

## 12. Fixture — RP2350

**Choice.** The fixture is an RP2350 board (Pico 2 class), with RP2040 as a
fallback. The reasons:

- Its PIO state machines (12 on the RP2350) handle edge-accurate capture,
  quadrature generation and I2C/SPI target emulation with bit-level faults.
- It is 3.3 V, like the S3, and costs little.
- USB CDC to the host.

The RP2350 also replaces the STM32H723 planned for aux Phase 12 (§12.5).

### 12.1 Firmware — `fixture/`

- A new top-level directory using the Pico SDK (C/C++). It gets its own
  `CLAUDE.md` and README.
- A `validate.py` check, `fixture`, builds it with zero warnings, and CI
  gets a job for it.
- Pure logic (command codec, plant model, quadrature schedule, BNO055
  register model) builds natively with native tests.
- The version follows the root `VERSION` (`tools/version.py`).

### 12.2 Host protocol

- **Framing.** COBS-framed binary over USB CDC with a CRC-16 per frame.
- **HELLO.** Gives the fixture protocol version, firmware version, board
  ID, capability list and channel map. The host refuses a version it
  doesn't know: no backward compatibility, the same rule as the DriveLink
  wire.
- **Control.** Small request/response messages: configure channel, start,
  stop, set output, reset target, query.
- **Bulk.** Edge-timestamp streams in their own message type, so traces
  don't block control.
- **Specification.** `fixture/docs/protocol.md`. It is separate from the
  DriveLink wire and versioned on its own.

### 12.3 Channels

- **Capture.** Up to 8 inputs. Each edge is timestamped by a PIO counter at
  the system clock (6.7 ns at 150 MHz). The firmware reduces edges to
  period, high time and edge counts, or streams raw edges.
- **Outputs.** Static levels, quadrature (rate, direction, index,
  glitches, A/B skew) and the plant emulator (D1).
- **Bus targets.** An I2C target (BNO055 register model, faults) and a UART.
- **Reset lines.** Open-drain only: DriveLink EN and GPIO0, aux EN and
  GPIO0.

### 12.4 Self-qualification

A run starts with these steps:

1. Generate PWM at three frequencies and quadrature at two rates on the
   loop pairs.
2. Measure them.
3. Compare against the fixture's stated resolution.
4. Record the result in the report.

The run refuses to start if the error is out of range.

### 12.5 Harness v1 — DriveLink pin plan (tentative; final in Phase C)

The bench pins collide. Actuator PWM and DIR are on 4/5, which are also the
aux I2C pins. 10–13 are aux SPI, and 14/15 are the buses' `boot0` lines in
`aux_bus_bench`. Harness v1 therefore uses other pins:

| Role | DriveLink GPIO | Fixture side |
|---|---|---|
| `pwm`, `dir` | 39, 40 | capture 0, 1 |
| `servo` | 41 | capture 2 |
| `enc_a`, `enc_b` | 17, 18 | quadrature out |
| `imu_sda`, `imu_scl` | 8, 9 (the example IMU's) | I2C target |
| `uart_tx`, `uart_rx` | 47, 21 | UART |
| `en`, `boot` | EN, GPIO0 | open-drain |

- Every signal line gets a 330 Ω series resistor, and the grounds are
  common.
- The strapping pins (0 except as BOOT, 3, 45, 46) and 38/48 stay free.
- Pin 42 stays free for the BNO055 bench wiring (41/42) used in the latest
  run.
- The final pinout and photos go in `docs/bench.md`.

Decided on 2026-12-10: the RP2350 is the only fixture. Its PIO captures
and injects faults on 10 MHz SPI and 100–400 kHz I2C, and the H723 is
dropped from the aux Phase 12 plan. Phase E qualifies the RP2350 at those
rates.

## 13. Self-hosted runner (Phase B1)

- **Workflow.** The private `drivelinkorg/drivelink-hil-ops` default branch
  owns `.github/workflows/hil.yml`. The non-admin Windows service registers
  only with this repo and uses `[self-hosted, windows, drivelink-bench]`.
  Public DriveLink workflows use hosted runners. The public `tools/tests`
  guard and the private workflow tests enforce the runner boundary.
- **Triggers.** A maintainer dispatches the private default branch with a
  public same-repo branch `ref` and its reviewed full `sha`. The hosted
  resolver verifies that the SHA is still the branch tip before queueing
  the bench. A schedule at 04:17 IST resolves the protected `hil_automation`
  tip once. Enable scheduling after the physical and dispatch gates. Change
  the resolved branch at promotion.
- **Integration review.** `hil_automation` requires a PR, the CI job selection
  check and the HIL offline unit check. The sole maintainer reviews the diff and
  all selected CI results before merging. The approval count for this branch is
  zero.
- **Steps.** Check out the resolved SHA. Use `hil.py run --suite nightly
  --build-host --ci-result FILE` to run `host-win` under the shared lock
  before the existing nightly suite. Review the exact report from that
  invocation, upload the evidence privately, and keep the test exit status.
  On dispatch, a GitHub-hosted job uses a repository-scoped GitHub App to
  comment on the public PR if its same-repo head and integration base still
  match. The comment contains the SHA, counts, reruns and restore status.
- **Contention.** Use `bench` concurrency and let an active workflow finish.
  If a local process owns the shared lock, the bench returns `Skipped: bench
  busy` before host validation or port access.
- **Reliability gate.** Count three consecutive nights with the required
  cases executed, validated evidence, and verified restore. Real firmware
  failures fail Actions and can still count toward the runner gate.
- **Recovery.** Before Phase C, a wedged board makes the run fail with the
  recovery command in the report. From Phase C, the fixture resets it
  through EN, and an optional switchable USB hub power-cycles it.

## 14. Open points

- Whether pytest is already in every CI image and in `setup_linux.sh`
  (Phase A1).
- How agent and ROS cases run through `wsl_serial.py run` inside a suite
  (Phase A3 or later): COM3 disappears from Windows while lent.
- `hil-app` mode in `bench_fw.py`, or a flash step in `hil.py`.
- Whether the plant emulator (D1) also feeds vdev scenarios, so one plant
  model serves both.
- A `hil-phase` skill like `aux-phase` (status note).
