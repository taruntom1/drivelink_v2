# Auxiliary controller — Implementation plan

How the [design](design.md) gets built: nine phases, each one PR into the
`aux_controller` feature branch, then one promote PR into `main`. Progress and
notes for later phases live in [status.md](status.md).

This file gives each phase its **scope** only. The detailed plan of a phase is
made when the phase starts (see the workflow below) and recorded in that
phase's section here, in the phase's own PR.

---

## Workflow

1. **Start.** Branch `aux_controller-phase-<N>` from the latest
   `aux_controller`. The `aux-phase` skill (in the user's skill folder) runs
   this workflow; `/aux-phase` takes the next phase, `/aux-phase 3b` a given
   one. Read [status.md](status.md) (its notes for this phase
   first), the [design](design.md), this phase's scope, and every `CLAUDE.md`
   on the paths the phase touches.
2. **Plan with the user.** Discuss the phase plan before writing code: a few
   questions at a time, each with options and a recommendation first. Record
   the agreed plan under the phase's section below (files, steps, tests,
   validation gate, exit criteria).
   - **Sub-phases.** Estimate the phase's size while planning. If it is more
     than about **4000 changed lines** (code, tests and docs; generated
     outputs not counted), split it into sub-phases `<N>a`, `<N>b`, … with the
     user. Each sub-phase has its own scope, gate and exit criteria, its own
     branch `aux_controller-phase-<N><x>` and its own PR into
     `aux_controller`, and its own row in [status.md](status.md). The first
     sub-phase's PR carries the phase plan.
3. **Build.** Implement the phase. Pure logic gets native tests; new components
   get a README; affected READMEs and `docs/` are updated in the same PR.
4. **Check.** Run the phase's validation gate with zero warnings, plus the
   [checks for the areas it touches](../../docs/development.md#checks-before-a-pr).
   Bench work follows [docs/bench.md](../../docs/bench.md); ask before driving
   output pins. Missing hardware makes a check deferred, recorded in the
   [hardware checklist](../hardware-checklist.md); actual runs go in the
   [hardware log](../hardware-log.md).
5. **Close.** Update [status.md](status.md): the phase state, and notes for
   later phases (findings, measurements, deviations from the design). Open a
   PR into `aux_controller` naming what ran locally and what is left to CI.
   Stop and wait for the user before starting the next phase.

Design changes found along the way are made in [design.md](design.md) in the
same PR and noted in the status file. Wire-protocol and safety-rule changes are
asked about first (root `CLAUDE.md`).

---

## Hardware on hand

Two ESP32-S3 devkits, an STM32F411 board, and a DC motor with a quadrature
encoder. No logic analyzer: bench timing is measured in firmware (timestamps,
counters, a GPIO toggled per exchange where a scope is not needed).

---

## Phases

### Phase 1 — Link protocol library

- **Scope:** the aux link protocol in `protocol/` (pure C++20, no allocation
  after construction): the cyclic command and state images built from a
  channel list, the config epoch, the mailbox message set and its fragment
  stream, the session messages (HELLO with the pin table, CONFIGURE with
  per-channel records and per-channel answers, START), the SPI frame codec
  (fixed length, multiple of 4, CRC-16), and the aux link version.
- **Tests:** round-trip, exact-length and malformed-input cases for every
  codec; fragmentation and reassembly with loss and reordering at the
  boundaries; epoch and sequence handling. In `protocol/test/`, registered in
  the firmware native build.
- **Out of scope:** any transport driver, firmware or host use. The aux link is
  board-internal, so the host wire and core version are unchanged.
- **Gate (indicative):** `python tools/validate.py --only gen native`, plus
  `fw fw-nolog host-win` if `protocol/` changes require them.

### Phase 2 — SPI link spike

- **Scope:** de-risk the SPI transport on two ESP32-S3 devkits before building
  on it. A minimal S3 slave and a DriveLink-side test app (in the manner of
  `firmware/test/uart_comm`) exchange fixed frames from Phase 1 at 1 kHz
  (and 2 kHz), with CRC and sequence checks. Measure, in firmware: lost and bad
  frames, the slave's re-arm time, master queue and fetch cost inside a
  real-time task, jitter of the exchange start, and the highest clean SPI
  clock on jumper wires.
- **Output:** measurements and conclusions in the status notes (and the
  hardware log); design changes if the S3 slave cannot keep up. Whether the
  spike code is kept as the seed of Phase 6 or thrown away is decided in the
  phase plan.
- **Gate (indicative):** zero-warning builds of the spike apps; the bench run
  recorded in the hardware log.

### Phase 3 — Core hook and shared module logic

- **Scope:** DriveLink changes with **no behaviour change** for existing
  types:
  - the core **end-of-tick hook** for instances (`Instance`, `loop.cpp`), with
    native tests and the core README;
  - the **parameterised refactor** of `actuator.pwm_dir`,
    `feedback.quadrature` and `actuator.servo_pwm` logic (item ids, diag codes,
    backend factory as traits), so a second instantiation is possible;
  - the **seam changes**: `QuadratureCounter::read` returning count, sample
    time and "new sample"; the velocity estimator skipping stale samples and
    using the real time between samples; `ServoOutput::setFallback` (no-op
    locally).
- **Tests:** the existing motor and servo native tests pass unchanged against
  the refactored code; new tests for the hook, the estimator with skipped
  samples and the fallback calls.
- **Gate (indicative):** `--only gen native fw fw-nolog host-win` (vdev builds
  the pure types). A bench regression smoke of a local motor and servo if the
  phase plan finds device behaviour could change.

### Phase 4 — Aux firmware common

- **Scope:** `aux_controller/common/`, pure C++20 and target-independent: the
  slave side of the session (HELLO, CONFIGURE validation of every record
  before any change, START), the cyclic image handling, the watchdog with
  safe states (motors PWM low and driver enable off, servos their fallback
  pulse), the **reversal rule**, CS-edge sample timing, pin-table checks
  (conflicts, peripheral capability, shared timer frequency, unsafe reset
  pins), and a target HAL interface for PWM/DIR, encoder counters, servo
  pulses, driver enable and SPI slave.
- **Tests:** `aux_controller/test/native/` against a fake HAL and a mock
  transport; a new `validate.py` check and its CI job.
- **Gate (indicative):** the new aux native check plus `gen native`.

### Phase 5 — DriveLink node and aux module types

- **Scope:**
  - definitions: the node type (`link.aux_spi`), `actuator.aux_pwm_dir`,
    `feedback.aux_quadrature`, `actuator.aux_servo_pwm`, their diag codes;
    regenerated headers and docs;
  - the node: SPI master backend driven from the loop tick and the end-of-tick
    hook, the session, `LinkDown` / `LinkLost` / `VersionMismatch` /
    `TimeoutTooShort`, the timeout-versus-loop-rate check, encoder count
    continuity across aux resets;
  - the aux types as second instantiations of the Phase 3 logic with the aux
    backend (atomic slots, force bits, output and fallback pulses);
  - a **simulated aux in vdev** running the Phase 4 common code behind an
    in-process transport, and a host smoke script on vdev.
- **Out of scope:** the S3 aux target (Phase 6).
- **Gate (indicative):** `--only gen native fw fw-nolog host-win` plus the
  vdev smoke; bare-board checks with no aux attached (instances run,
  `LinkDown` blocks ARM, add/save/reload).

### Phase 6 — ESP32-S3 aux target

- **Scope:** `aux_controller/targets/esp32s3/`, an ESP-IDF project on the Phase
  4 common code: SPI slave with DMA, MCPWM/PCNT/LEDC HAL, driver enable, the
  S3 pin table, USB flashing. A `validate.py` build check and its CI job;
  `tools/version.py` covering the aux build.
- **Gate (indicative):** zero-warning build of the target, the aux native
  check, `gen native`.

### Phase 7 — Two-devkit HIL

- **Scope:** DriveLink and the S3 aux on the bench, the motor with its encoder
  on the aux: a `controller.cascade_pid` loop through the aux, servo output and
  fallback, lost-cycle rates, watchdog trip, aux reset recovery while disarmed,
  link loss while armed, MOSI cut, the reversal rule under lost frames, host
  and ROS-facing behaviour through the agent. Bench checks and pass criteria in
  the hardware checklist; runs in the hardware log.
- **Gate (indicative):** the bench checks plus `python tools/validate.py full`.

### Phase 8 — STM32F411 target

- **Scope:** `aux_controller/targets/stm32f411/`: CMake with arm-none-eabi and
  STM32 LL, SPI2 slave with double-buffered DMA and NSS resync, timer HAL
  (encoders, motor PWM, servo PWM), driver enable, the F411 pin table with
  unsafe reset pins, a build check and CI job with the toolchain. Verify the
  open facts (AF pins, JTAG pulls) against the datasheet and RM0383. Repeat
  the Phase 7 bench checks on the F411.
- **Gate (indicative):** zero-warning target build, the aux native check, the
  F411 bench checks.

### Phase 9 — Aux firmware updates

- **Scope:** the aux-update core family (**core v13**, a wire change, asked
  about before it starts): BEGIN, WRITE, FINISH, ABORT, STATUS; the background
  job on the node with the SPI handoff while disarmed; STM32 ROM-bootloader
  flashing through NRST and BOOT0 (verify AN2606 for SPI2 on PB12–15);
  `VersionMismatch` recovery. Firmware, host library, CLI, agent, GUI, ROS,
  vdev, the Python HIL reference and `docs/protocol/` change together.
- **Gate (indicative):** `python tools/validate.py full`; flashing the F411 aux
  from the host on the bench.

### Promote

- **Scope:** PR from `aux_controller` into `main` once every phase is merged,
  all CI jobs are green and deferred hardware checks are recorded.
