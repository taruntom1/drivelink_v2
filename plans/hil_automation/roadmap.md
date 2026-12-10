# HIL automation — Roadmap

How the [design](design.md) gets built: phases A to E, each built as one or
more PRs into the `hil_automation` feature branch, then one promote PR.
A1–B1 reached `main` with the early `aux_controller` promote on 2026-12-10;
from C1 on, read "`hil_automation`" below as `main` (branch from it, PR into
it, no sync PR).
Progress, handoffs and notes for later phases live in [status.md](status.md).

This file gives each phase its **scope**, **gate** and **dependencies**.
When a phase starts, its detailed plan is made with the user and recorded
in its section here, in that phase's own PR.

---

## Workflow

1. **Start.** If `aux_controller` has moved since `hil_automation` last took
   it, open a **sync PR** that merges `origin/aux_controller` into
   `hil_automation`. Then branch `hil_automation-phase-<id>` from the latest
   `hil_automation`.

   Read, in this order:
   1. [status.md](status.md): the notes for this phase first, then the
      handoffs it links.
   2. The [design](design.md).
   3. This phase's scope.
   4. Every `CLAUDE.md` on the paths the phase touches.

   A phase that needs an earlier phase's code starts only after that phase
   is merged.
2. **Plan with the user.** Before any code, agree the phase's detailed plan,
   a few questions at a time, with options and a recommendation. Record it
   in `phase-<id>.md` in this folder (for example [phase-a1.md](phase-a1.md)),
   linked from the phase's section below:
   - files,
   - ordered steps as a checklist,
   - tests for each step,
   - the gate,
   - bench runs,
   - exit criteria.

   A phase over about 4000 changed lines splits into sub-phases (`A1`,
   `A2`, …). Each sub-phase has its own branch, PR and status row.
3. **Build.** Implement step by step. Tests land with the code they test,
   and pure logic gets native or unit tests. New components get a README,
   and affected READMEs and docs are updated in the same PR. The commit
   that finishes a step ticks it and updates the section's `Next:` line.
4. **Check.** CI is the gate (the `ci:full` label for a full run when
   needed); iterate locally with `--only` and `quick`, at zero warnings, and
   run the phase's bench runs.
   Until Phase A3 merges, the present bench rule applies: ask before
   driving output pins. Missing hardware makes a check deferred: record it
   in the [hardware checklist](../hardware-checklist.md). Actual runs go in
   the [hardware log](../hardware-log.md).
5. **Close.** Update [status.md](status.md): the state, a **handoff note**
   and notes for later phases. Open the PR into `hil_automation`, naming
   what ran locally and what is left to CI. Stop for the user before the
   next phase.

Design changes found along the way are made in [design.md](design.md) in the
same PR and noted in status. Ask first before changing a safety rule, the
DriveLink wire or the fixture protocol, as the root `CLAUDE.md` requires.

## Continuity

- **Inside a phase.** The phase's plan file has its checklist and a `Next:`
  line at the top. A session that stops mid-step commits its work in
  progress and says so in `Next:`.
- **Across phases.** A handoff note in status tells later phases:
  - what they can use, with links to the READMEs,
  - known limits,
  - deviations from the design.

  Notes aimed at a specific later phase go under "Notes for later phases"
  and name that phase.
- **Bench state.** Each phase that touches the bench leaves the
  [board state](../hardware-checklist.md#board-state) current.

---

## Phase A — Harness, runner and bare-board automation (no new hardware)

Expected to split into four sub-phases.

**A1 — Bench library.** Detailed plan: [phase-a1.md](phase-a1.md).
- `host/test/bench/` with `cli`, `endpoints`, `vdev`, `layout`, `console`,
  `stacks`, `wait` and `evidence` (design §4).
- Unit tests with a fake CLI.
- Move the shared plumbing of `hardware_smoke`, `capture_smoke`,
  `testgen_smoke`, `imu_smoke`, `loop_affinity_smoke`, `time_smoke`,
  `identity_smoke`, `aux_bus_bench` and `aux_hil_bench` onto it. Their
  command lines stay the same. The scripts import shared helpers directly.
- Use `unittest` in A1. Confirm or provision pytest for the A2 CI gate.
- Gate: `host-win` and `host-linux` (the vdev CTests still pass), `gen`,
  `native`, and the bare-board run of each moved script once, by hand,
  logged.

**A2 — pytest harness and inventory.** Detailed plan: [phase-a2.md](phase-a2.md).
- `host/test/hil/`: the `conftest`, the `hil` marker, the fixtures and
  `--target vdev|bench` (design §5).
- `bench.local.toml` parsing and `docs/bench.example.toml` (§6).
- The bench lock.
- The scripts of design §8.1 as harness tests, with the uart_comm suite
  under `hil-app`.
- A `host-hil-vdev` CTest. Retire separate vdev CTests as they become
  covered.
- Gate: `host-win`, `host-linux`, `gen`, `native`, and the harness's bare
  suite run by hand at the bench with `pytest --target bench`, logged.

**A3 — Runner, evidence and the rule change.** Detailed plan: [phase-a3.md](phase-a3.md).
- `tools/hil.py` with `run`, `status`, `lock`, `review` and `log` (§7):
  - suites,
  - preflight,
  - image handling through `bench_fw.py`, which gains a `hil-app` mode,
  - rerun once,
  - restore and the bench-refusal check,
  - `report.json`,
  - the stack gate with `stack_baseline.json`,
  - log drafting.
- Checklist IDs and `Automated by:` lines for what the bare suite covers.
- **Safety rule text** in the root `CLAUDE.md` and `docs/bench.md`
  (design §9), agreed with the user in this PR.
- `validate.py --only hil-unit` for the harness's and runner's own unit
  tests, in `quick` and a CI job.
- `docs/development.md` gets "Automated bench runs" and updates its
  "Hardware" bullet.
- Gate:
  - `gen`, `native`, `host-win`, `hil-unit`.
  - `hil.py run --suite bare-bench` passes twice in a row unattended.
  - A deliberately low stack baseline trips the gate.
  - The drafted log row matches the run.

**A4 — Conformance and affected selection.** Detailed plan: [phase-a4.md](phase-a4.md).
- The descriptor-driven conformance test (§8.2) on vdev and the bench.
- The exclusions list with reasons.
- `--affected` selection.
- The `docs/adding-a-module.md` step.
- Gate: as A3, plus the conformance run on both targets.

**Depends on:** nothing. **Exit:** one command runs the bare-board suite
unattended and drafts the log row.

## Phase B1 — Nightly and dispatched runs

Detailed plan: [phase-b1.md](phase-b1.md).

- `.github/workflows/hil.yml` in the private control repository, on its self-hosted Windows runner (design §13):
  - `schedule` at 04:17 IST after qualification and `workflow_dispatch` with `ref` and `sha` inputs,
  - the `bench` concurrency group,
  - "bench busy" skips,
  - the artifact upload,
  - the PR comment.
- Runner setup documented in `docs/bench.md`: service account, labels,
  repository Actions settings.
- A `tools/tests` check that public workflows cannot name `drivelink-bench`.
  The private workflow tests enforce its trigger and runner label rules.
- Gate:
  - A dispatched run on a branch produces the artifact and the comment.
  - A run while the lock is held skips.
  - Three consecutive scheduled runs with complete coverage, reviewed evidence,
    and verified normal restoration. A genuine firmware failure counts toward
    runner reliability. Log them.

**Depends on:** A3. A4 is not required.

## Phase C — Fixture v1 (F1–F4) and harness v1

Expected to split into C1 (firmware skeleton) and C2 (capabilities).

**C1.**
- `fixture/`, a Pico SDK project, with its `CLAUDE.md` and README.
- The host protocol and `fixture/docs/protocol.md` (§12.2).
- HELLO.
- Open-drain reset and boot lines.
- The self-qualification loop.
- `host/test/bench/fixture.py`.
- The `fixture` validate check and CI job, and native tests for the codec.
- Harness v1 wiring (§12.5), approved before anything is wired, and
  documented in `docs/bench.md`.

**C2.**
- Edge-timestamp capture and its reductions.
- GPIO read and drive.
- The quadrature generator.
- Fixture tests:
  - PWM frequency and duty sweep,
  - servo pulse and period (S5-2),
  - time from DISARM to safe outputs,
  - the reversal rule,
  - encoder count, direction, rate, overflow and glitches.
- Fixture-driven reset replaces manual reset prompts.
- The `fixture` suite joins `nightly`.

**Gate:**
- Self-qualification passes.
- PWM measured by the fixture agrees with a scope within the stated
  resolution, once, logged.
- Encoder counts match the generated quadrature.
- An EN reset recovers a board stalled with `bench-stall`.
- Checklist items closed by automation are marked.

**Depends on:** A3. B is not required.

## Phase D — Emulators (F5–F7)

- **D1, plant emulator.** A DC motor model (gain, time constant, friction,
  counts per revolution) reads PWM and DIR and drives quadrature. Tests:
  - closed-loop velocity and position tracking,
  - testgen step and chirp,
  - Tune and plant identification against known parameters,
  - `--stall` with the encoder stopping.
- **D2, BNO055 I2C target.** A register model with faults (NACK, clock
  stretch, held lines, bad data). Tests:
  - IMU signals and #136 scaling,
  - missing and late sensor,
  - calibration save and restore.
- **D3, UART endpoint.** The Runtime settings 5b real pin-change trial. It
  drives a new TX pin, so its pins must be in `harness.roles`.
- Gate: each emulator's native model tests, its fixture tests in the
  nightly, and one bench run of each logged.

**Depends on:** C2.

## Phase E — Aux bus tap and fault injection (F8)

- The fixture taps the Phase 7 S3↔S3 SPI and I2C harness, or sits between
  the boards on it. It decodes cyclic and packed frames and injects faults:
  - SDA or SCL held,
  - the request cut,
  - a malformed peer reply before a healthy one.
- The four Phase 12 digital-fixture checklist rows become automated tests.
  `aux_hil_bench` checkpoints become fixture actions where the harness
  allows.
- The RP2350 replaces the STM32H723 in the aux Phase 12 plan (decided
  2026-12-10, recorded in both plans and design §12.5).
- Gate: fixture qualification at 10 MHz SPI and 100/400 kHz I2C, the four
  rows passing in the nightly, and a log entry.

**Depends on:** C2, and the aux Phase 7 harness.

## Promote

Merge `hil_automation` into `aux_controller`, or into `main` if
`aux_controller` has been promoted by then. Before the merge:

- Update the private workflow to resolve and test the protected promoted branch.
- Remove anything temporary named in status.
- Update `docs/development.md` and `docs/bench.md`.
- Run the full gate.

Done early on 2026-12-10: `hil_automation` merged into `aux_controller`
(#220), which was promoted into `main` (#221). The private workflow
resolves `main` since drivelink-hil-ops#1.
