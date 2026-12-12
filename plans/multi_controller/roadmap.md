# Multi-controller support — Roadmap

How the [design](design.md) gets built: phases M0 to M14, each one or more
PRs into `main`. The v13 wire phase (M4) is the exception: its sub-phases
are PRs into a short-lived `multi_controller-v13` branch, promoted into
`main` once (D-56). Progress, handoffs and notes for later phases live in
[status.md](status.md), and the decisions in [decisions.md](decisions.md).

This file gives each phase its **scope**, **gate** and **dependencies**.
When a phase starts, its detailed plan is made with the user and recorded
in `phase-<id>.md` in this folder, linked from the phase's section below.

---

## Workflow

The `/multi-phase` skill runs this workflow:
[`.claude/skills/multi-phase/SKILL.md`](../../.claude/skills/multi-phase/SKILL.md)
for Claude Code, with `.agents/skills/multi-phase/SKILL.md` a short stub
for Codex and Antigravity.

1. **Start.** Branch `multi_controller-phase-<id>` from the latest `main`.
   An M4 sub-phase instead branches from `multi_controller-v13`: if `main`
   has moved, first merge `origin/main` into `multi_controller-v13` in a
   sync PR. Then read, in this order:
   1. [status.md](status.md): the notes for this phase first, then the
      handoffs it links.
   2. The sections of the [design](design.md) the phase implements, and the
      [decisions](decisions.md) they cite.
   3. This phase's scope.
   4. Every `CLAUDE.md` on the paths the phase touches.

   A phase that needs an earlier phase's code starts only after that phase
   is merged (into `main`, or into `multi_controller-v13` for M4b1, M4b2 and M4c).
   Nothing is stacked on an open branch.
2. **Plan with the user.** Before any code, agree the phase's detailed plan,
   a few questions at a time, each with options and a recommendation first.
   Record it in `phase-<id>.md`:
   - the files,
   - the ordered steps as a checklist,
   - the tests for each step,
   - the gate,
   - the bench runs,
   - the exit criteria.

   A phase over about 4000 changed lines (code, tests and docs; generated
   outputs not counted) splits into sub-phases (`M2a`, `M2b`, …), each
   with its own branch, PR and status row.
3. **Build.** Implement step by step. Tests land with the code they test,
   and pure logic gets native tests. New components get a README, and
   affected READMEs and docs change in the same PR. The commit that finishes
   a step ticks it and updates the `Next:` line of `phase-<id>.md`.
4. **Check.** Run the phase's gate with zero warnings, plus its bench runs.
   Bench work follows [docs/bench.md](../../docs/bench.md). Ask before
   driving output pins, except under the standing approval for declared
   unconnected pins (on the H723 only after M10's qualification, D-74). Missing
   hardware makes a check deferred: record it in the
   [hardware checklist](../hardware-checklist.md) with a named later phase.
   Actual runs go in the [hardware log](../hardware-log.md).
5. **Close.** Update [status.md](status.md): the phase state, its
   **handoff note** and any notes for later phases. Open the PR, naming what
   ran locally and what is left to CI. Stop for the user before the next
   phase.

Design changes found along the way are made in [design.md](design.md) in
the same PR, logged in [decisions.md](decisions.md) and noted in status.
Ask first before changing a safety rule or the wire, as the root `CLAUDE.md`
requires. The v13 wire changes listed in design §6 are already agreed;
their exact encodings are planned with the user in M4a–M4c.

## Continuity

- **Inside a phase.** `phase-<id>.md` has the checklist and a `Next:` line
  at the top. A session that stops mid-step commits its work in progress
  (never a stash) and says so in `Next:`.
- **Across phases.** A handoff note in status tells later phases:
  - what they can now use, with links to the READMEs,
  - known limits,
  - deviations from the design.

  Notes for a specific later phase go under "Notes for later phases" and
  name that phase. A phase that changes a later phase's scope edits it here
  in its own PR. Deferred work always moves into a named later phase.
- **Other lines.** Aux Phases 9–12 and HIL C1–E also branch from `main`.
  A multi-controller phase that changes their assumptions edits their
  scopes ([aux implementation plan](../aux_controller/implementation.md),
  [HIL roadmap](../hil_automation/roadmap.md)) in its own PR.
- **Bench state.** Each phase that touches the bench leaves the
  [board state](../hardware-checklist.md#board-state) current.

## Validation and CI

- **CI is the gate; local checks are for iterating** (D-63, D-64,
  [checks before a PR](../../docs/development.md#checks-before-a-pr)):
  - Locally, use the rows of that table for the areas the PR touches,
    `--only` while building and `quick` before pushing, at zero warnings,
    plus the phase's bench runs. No local `full`.
  - A phase that adds or changes a check or a toolchain runs that check
    once locally on Windows.
  - The `ci:full` label runs every CI job on both architectures. It goes on
    M1 (paths everywhere), M6 and M9 (new checks and a toolchain), and the
    M4 promote. M5's change to `tools/validate.py` already selects every
    job.

  The table gains rows as the checks appear:

  | What changes | Checks to iterate with besides `gen` and `native` |
  |---|---|
  | `hwcaps/`, its generators or board YAML | the `hwcaps` tests, `fw-s3`, `fw-h723` (once it exists), `host-win`, `aux-native` |
  | `firmware/platforms/stm32/`, `firmware/targets/stm32h723/`, the Arm toolchain or `vendor/` | `fw-h723`, and `aux-f411` once it exists |
  | `firmware/platforms/esp_idf/`, `firmware/targets/esp32s3/` | `fw-s3` (and `fw-s3-hil-app` for the link layer or its config), `aux-s3` for the shared HALs |

- **CI.** Each new check gets its scoped inputs (so `--affected` picks it),
  a `CI_JOBS` entry and a CI job. `CiJobsTest` fails when they disagree.
  PRs into `multi_controller-v13` run what `--affected` picks, and the v13
  promote PR into `main` runs everything.
- **The PR names** which checks ran locally, at which commit, and which are
  left to CI.

---

## Hardware on hand

- The S3 bench: the main board (COM3/COM4) and the aux devkit (COM5), see
  [docs/bench.md](../../docs/bench.md).
- A WeAct MiniSTM32H723. On 2026-12-10 it enumerated in ROM DFU as
  `0483:DF11`.
- No SWD probe, spare USB-UART adapter or logic analyzer (D-30). The RP2350
  (HIL fixture) arrives in a few days.

---

## M0 — Plans

- **Scope:** decisions, planning aid, this design, roadmap and
  status, the `/multi-phase` skill, and edits to the aux Phase 9 and 10
  scopes and a HIL note (D-60). The findings file of the session before was
  deleted here; its code-level facts are status notes (D-62).
- **Gate:** plans-only; `gen` if any `docs/` or skill text changes.
- **Depends on:** nothing.

## M1 — S3 project move and check names

[Implementation checklist](phase-m1.md).

- **Scope:** move the IDF project from `firmware/` to
  `firmware/targets/esp32s3/` (its `CMakeLists.txt`, `main/`,
  `sdkconfig.defaults` and fragments, `partitions.csv`, project Kconfig,
  and `firmware/notices/` as `firmware/targets/esp32s3/notices/`, D-76).
  `firmware/components/` and `firmware/test/` stay. Rename the checks to
  `fw-s3`, `fw-s3-hil-app` and `fw-s3-package` (D-51). Follow the move in:
  - `tools/` (`validate.py`, `dev.py`, `bench_fw.py`, `package_fw.py`,
    `jtag.py`, `version.py`, `hil.py`);
  - `.github/workflows/`, `CI_JOBS`, `.vscode/tasks.json`;
  - the docs, the guide, `firmware/CLAUDE.md`, the root `CLAUDE.md`;
  - `docs/bench.md` and the HIL harness paths;
  - verify the existing drivelink-hil-ops integration through `tools/hil.py`
    at the tested commit (D-78).

  Traps found in review:
  - the no-log filter in the project `CMakeLists.txt` builds its
    first-party paths from `${CMAKE_SOURCE_DIR}/components` and `/main`;
    after the move it must name `firmware/components` (and, from M2,
    `firmware/platforms/esp_idf`), or `fw-nolog` silently keeps the
    first-party logs;
  - IDF stops finding `firmware/components/` on its own, so the project's
    `EXTRA_COMPONENT_DIRS` names it;
  - `package_fw.py` and the `validate.py` notices step read
    `firmware/notices/`; `tools/tests/test_partitions.py` reads the partition
    table by path.

  Behaviour-neutral: the built app must match the pre-move build apart from
  paths in its build metadata.
- **Gate:** CI with `ci:full`, which includes `fw-nolog`. The bare suite on
  the S3 (`tools/hil.py run --suite bare`) with the moved build.
- **Depends on:** M0, and the CI-gate rule
  ([#224](https://github.com/drivelinkorg/drivelink_v2/pull/224)) merged.

## M2 — Platform layer on the S3 (behaviour-neutral)

### M2a — FreeRTOS backend, host link and identity

[Implementation checklist](phase-m2a.md).

- **Scope:**
  - Add the shared FreeRTOS `core_os` backend (D-31) and move IDF-specific
    `core_os` sources to `firmware/platforms/esp_idf/`.
  - Split `uart_comm` into `components/link/` and the IDF UART transport.
    The link owns its RX and TX workers (D-32, D-79).
  - Migrate `CoreLink`, the diagnostics reporter, startup and the
    standalone UART app. Add the platform identity source and make the
    CMake and validation paths discover the new sources.
- **Gate:** `quick`, `fw-s3`, `fw-nolog`, `fw-s3-hil-app`, `aux-s3`, the
  bare suite and the UART HIL campaign (`--suite nightly --only test_uart_comm`).
- **Depends on:** M1.

### M2b — Buses, HAL and module backends, header and build cleanup

[Implementation checklist](phase-m2b.md).

- **Scope:** add the SPI/I2C master seam. Move `motor_hal`,
  `rotary_encoder_hal`, `servo_hal`, the IDF parts of `mod_bus` and the
  remaining module `src/idf/` backends into `firmware/platforms/esp_idf/`.
  Finish removing IDF types and logging from shared headers, extend the
  remaining CMake files to the three-build pattern, and update the aux S3
  component paths. The wire error category waits for v13.
- **Gate:** `quick`, `fw-s3`, `fw-s3-hil-app`, `fw-nolog`, `aux-s3`, the
  bare suite and the UART HIL campaign. The main and both aux S3 builds
  pass with the relocated backends.
- **Depends on:** M2a.

## M3 — `hwcaps`

Splits into M3a and M3b (~5,300–7,200 non-generated lines combined).

### M3a — Core library, checker, `vendor/` tool and MCU generator

[Implementation checklist](phase-m3a.md).

- **Scope:**
  - The `hwcaps/` pure C++20 library (D-17, D-21): types, MCU/board data model, bounded allocation-free checker (§5), and the registry of MCU kinds, board ids, and link transports.
  - The first `vendor/` entry, `STM32_open_pin_data` (BSD-3-Clause, `STM32H723VGT6` and `STM32F411CEU6`), with `vendor/MANIFEST`, `vendor/.gitattributes`, `vendor/README.md`, and `tools/vendor.py` (`--check`, `fetch`, `verify-upstream`) with unit tests (D-50).
  - The MCU-table and registry generator (`tools/hwcaps/gen.py`, D-26) for ESP32-S3 (hand-written spec), STM32H723VGT6, and STM32F411CEU6, with unit tests under `tools/hwcaps/tests/`, outputs committed and checked in `gen`.
  - `hwcaps/test/` unit tests joined into `native` (`firmware/test/native/CMakeLists.txt`), including `--wrap=malloc` zero-allocation checks for the checker.
  - `tools/validate.py` (`gen` steps and `native` inputs) and `docs/development.md`.
- **Gate:** `gen`, `native`, `quick` locally on Windows (zero warnings); CI (`native-tests` + affected jobs). No S3 firmware or bench changes.
- **Depends on:** M1. Independent of M2.

### M3b — Board YAML, boards, type needs, S3 switch-over and packaging

[Implementation checklist](phase-m3b.md).

- **Scope:**
  - Board YAML schema and generator (D-41): C++ `Board` data, `hwcaps` table hash, and docs pin tables, checked in `gen`.
  - Board files (`hwcaps/boards/`): S3 main devkit (matching `gpio_policy` allowed set), S3 aux devkit SPI/I2C boards, WeAct MiniSTM32H723 (reserve soldered/system pins: crystals, SWD, USB, SPI1+OSPI1 flash, LED PE3, Key PC13; keep TFT LCD, MicroSD, and DCMI pins usable with `BoardUsed`/labels; flag `PA15` `UnsafeAtReset`).
  - Type-need annotations in `protocol/defs/` and their generated `hwcaps` data (D-18, D-29).
  - `hwcaps/package.xml` and ROS/Debian packaging integration (`tools/ros_packages.py`, `tools/package_ros.py`, `tools/version.py`).
  - Add `STM32_open_pin_data` (BSD-3-Clause) to firmware and host notices when S3/host link `hwcaps`; link `hwcaps` into `aux-native` (strict C++20 without extensions).
  - Core checks pins with the S3 board's table in place of `gpio_policy` (behaviour-neutral: same allowed pins), and the IMU bus checks its pins and port on the board (`mod_imu_bno055/src/bus.cpp`); the full checker is M4b1.
- **Gate:** CI with `ci:full` (a new ROS package). Locally `gen`, `native`, `fw-s3`, `host-win`, `aux-native`, `quick`; `ros`, `ros-deb`, `deb`, and `ros-deb-install` left to CI if WSL can't run them. The bare suite on the S3 (pin refusals unchanged).
- **Depends on:** M3a.

## M4 — Wire v13 (on `multi_controller-v13`)

Cut `multi_controller-v13` from `main` after M2b and M3 merge. Each
sub-phase is a PR into it. Firmware, host, vdev, the Python HIL reference
and `docs/protocol/` change together in each one. Each protocol bumps once
(D-66): core 13, diag 4 and agent 4 in M4a, the aux link in M4b2.

### M4a — Identity, errors and system commands

[Approved checklist](phase-m4a.md).

- **Scope:** design §6 items 1 (GET_INFO identity, the length-prefixed
  device id), 2 (registered types, per-target hash), 3 (loop core
  validation), 5 (portable errors), 7 (reboot to loader, on the S3: ROM
  download mode), 9 (link settings on USB: the link pin checks and the
  factory link's closed pins follow the board's link transport). Host: CLI `info`, GUI identity
  and pin names, agent (its device and Online records and its history
  format), ROS, vdev `--board` (D-54). Docs: `core.md`, `agent.md`,
  `diag.md`, `imu.md`.
- **Gate:** `gen`, `native`, `fw-s3`, `fw-s3-hil-app`, `fw-nolog`,
  `host-win`, `agent` (WSL), `ros` and `host-linux` as the PC allows. The bare suite and UART
  HIL on the S3. Reboot-to-loader on the S3 bench.

### M4b — Explicit units, type needs and the device checker

- **Scope:** design §6 item 4 and §5, in two sub-phases:
  - **M4b1** ([approved checklist](phase-m4b1.md)): `unit` params on
    peripheral types (with `ledc_timer` on the S3's `servo_pwm`, D-70) and
    the `HwUnit` item flag (D-86, D-90); the `hwcaps` checker at layout
    validation with a detail per conflict (D-91), unsafe-at-reset outputs
    refused (D-93); the S3 pools take explicit units only (D-68, D-94),
    and the aux's existing CONFIGURE planner passes the unit it picks until
    M4b2; the factory layout moves into the main boards' YAML as their
    default layout, the WeAct's with its loops only (D-83, D-89); the I2C
    `port` of `bus.i2c` and `imu.bno055` becomes the hwcaps `unit` (STM32
    numbers from 1). A v12 layout falls to factory; no migration (D-69).
    - **M4b2** ([approved checklist](phase-m4b2.md)): item 11: the aux HELLO with board id and hash, CONFIGURE
    records with explicit units, `kAnyUnit` gone, the aux link bump (D-25,
    D-29, D-68), `aux_common` on `hwcaps`, the aux devkit boards with
    explicit units, and type-need annotations on the aux-pin types
    (`aux_pwm_dir`, `aux_servo_pwm`, `aux_quadrature`, `aux_cascade_pid`).
    Since M4b1 the S3 aux target already passes the planner's `unit` and
    `freq_slot` to pools that take explicit units only (`s3_hal.cpp`), so
    M4b2 replaces where the unit comes from, not the pools.
- **Gate:** as M4a, plus `aux-native` and `aux-s3`. The bare suite on the
  S3, and the Phase 7 two-devkit aux smoke (disarmed).

### M4c — App descriptor, OTA identity and structured diagnostics

[Approved checklist](phase-m4c.md).

- **Scope:** design §6 items 6 (app descriptor, platform-neutral OTA image
  check, error body) and 8 (task stats, loop placement, crash record), and
  10's diag code (USB link loss, used by M7). The A3 stack gate and the
  loop-affinity smoke read the link, not COM4. `jtag.py` decodes the crash
  record.
- **Gate:** as M4a, plus `fw-s3-package` and `hil-unit`. On the S3: OTA
  (including an interrupted update), the bench crash command and its
  record, and the stack gate from the link.

### M4 promote

[Approved checklist](phase-m4-promote.md).

- **Scope:** merge `main` into `multi_controller-v13` (a last sync PR),
  then a PR into `main`.
- **Gate:** CI with `ci:full`, every job green. Reuse recorded M4a–M4c
  passes if the S3 application and aux firmware inputs and the test paths
  are equivalent after the sync (D-103). Repeat affected cases on the
  promotion head if equivalence cannot be shown. Carry any unrun hardware
  cases in the [hardware checklist](../hardware-checklist.md).

## M5 — Retire the S3 console

[Implementation checklist](phase-m5.md).

- **Scope:** no console text on the S3 (D-38): drop the console output and
  `ESP_LOGx`/`DIAG_*` text, retire `fw-nolog`, and update the firmware
  rules (`firmware/CLAUDE.md`, `components/CLAUDE.md`), `docs/bench.md`
  (COM4) and the HIL inventory. Native USB keeps JTAG and esptool.
- **Gate:** CI (a check retires, so every job runs). The bare and
  bare-bench suites on the S3 with no console capture.
- **Depends on:** M4 promoted.

## M6 — Arm toolchain, `vendor/` and the H723 skeleton

[Implementation checklist](phase-m6.md).

- **Scope:**
  - The pinned Arm GNU Toolchain (`14.3.rel1`, GCC 14.3.1: a `tools/setup_linux.sh` `arm` profile, a
    version-checked `tools/setup_windows.py arm` install), shared with `aux-f411` (D-6).
  - In `vendor/`: CMSIS core, the CMSIS H7 device headers, the H7 LL
    drivers used by M6 (HAL waits for phases that use it), and the FreeRTOS kernel
    (`ARM_CM4F` port per `ARM_CM7/ReadMe.txt` for CM7 `r1p2`), with notices
    entries. TinyUSB and littlefs move to M7.
  - The `firmware/platforms/stm32/` skeleton and
    `firmware/targets/stm32h723/` (toolchain file, single-source memory map
    and linker scripts for the app and bootloader, startup, clocks, caches
    and full MPU map (D-46), and a minimal FreeRTOS + IWDG app: LED blink
    codes, K1 fault/DFU triggers, and versioned SRAM4 crash/handoff record).
  - The minimal sector-0 loader (D-71): POR/BOR ECC guard, magic-word check,
    reset-flags capture, and ROM DFU entry before `.data`/`.bss`/anything starts,
    otherwise a jump to the app in sector 1. M9 grows it.
  - DFU flashing through the STM32CubeProgrammer CLI, found through
    `DRIVELINK_STM32_PROGRAMMER_CLI` (or `PATH`, D-72), and
    `firmware/targets/stm32h723/notices/` (D-76).
  - The `fw-h723` check and its `amd64` CI job (`image-arm`).
  - Verify the facts this phase relies on: RM0468 flash, RAM, wait states and
    that a system reset stops a software-started IWDG, the reset pin states
    (design §19), and AN2606 system-memory entry.
  - Add `docs/adding-a-target.md`.
- **Gate:** CI with `ci:full`, and `fw-h723` once locally on Windows (the
  Windows toolchain install). On the bench: read option bytes, loader-only
  no-app LED code, flash loader+app and start via `-s` and `NRST`, power-cycle,
  force a `UsageFault` and read the crash record's LED code once, and enter
  ROM DFU through the magic word past the ~4 s IWDG timeout.
- **Depends on:** M1, M3 (the `vendor/` manifest tool). Can run in parallel
  with M2 and M4.

## M7 — H723 core bring-up

- **Scope:**
  - Vendor TinyUSB and littlefs (`vendor/MANIFEST` and H723 notices).
  - The STM32 `core_os` backends (D-31): clock and `TaskTimer` on a pinless
    timer and DWT (D-44), memory, atomics, boot info, the crash record.
  - The USB CDC transport on TinyUSB with the detach-DISARM rule (D-35,
    D-36) and the USB identity: a pid.codes test PID and the UID as serial
    (D-52, D-75).
  - Core and the mock types, the littlefs KV on the NOR (D-43, plus ST HAL
    OSPI/SPI files as needed), the IWDG
    supervisor (D-45), the device identity (UID), and the WeAct's modules
    in the default layout of its board YAML (D-83): M4b1 gave it the two
    loops on core 0 and the boot already builds the factory layout from it
    (D-89).
  - Reboot-to-loader to ROM DFU.
  - Agent discovery, and `bench_fw.py` DFU flashing. The deploy udev rules
    (`host/agent/deploy/70-drivelink.rules`, shipped in the `.deb`) match
    the H723's USB identity.
  - Measure time sync over CDC (design §7).
  - [M7a](phase-m7a.md): RTOS, platform clock and memory, loader recovery,
    crash record, USB CDC and shared Link. Depends on M4 promoted and M6.
  - M7b: NOR, KV, the remaining timer adapters and watchdog supervision.
    Depends on M7a.
  - M7c: Core and mock layout, USB-loss DISARM, agent discovery, host tools
    and the full bench gate. Depends on M7b.
- **Gate:** `fw-h723`, `native`, `host-win`, `agent`. On the bench: the
  device enumerates, the CLI reads `info`, layouts and params apply,
  SAVE/REVERT survive a reboot, the conformance suite on mock types passes
  by hand, a host-side detach while armed (the PC disables the board's USB
  device with `pnputil`, with approval) DISARMs (D-73), a starved loop trips the
  watchdog with a crash record. If bring-up stalls without SWD, use the
  `debugprobe` escalation (D-39).
- **Depends on:** M4 promoted, M6.

## M8 — Bench and HIL with two main boards

Before closing M8, revisit the [deferred M4b2 devkit-pair smoke](../hardware-checklist.md#m4b2-aux-link-v3-on-the-devkit-pair) if the S3 aux devkit is available.

- **Scope:**
  - The inventory with several main boards (kind, flash method, ports,
    declared unconnected pins), and one lock per board (D-53).
  - Flashing per kind in the runner (esptool; reboot-to-loader plus DFU),
    and the H723 in the bare suites and conformance.
  - The nightly in drivelink-hil-ops for both boards.
  - The H723's inventory entry with its declared unconnected pins, for
    M10's qualification (D-74).
  - The H723 in the hardware checklist's board state.
- **Gate:** `hil-unit`, `host-win`, `gen`. Bare suites on both boards,
  including one parallel run.
- **Depends on:** M7.

## M9 — H723 bootloader and OTA

- **Scope:**
  - The bootloader (D-42): install, rollback and boot counting, with its
    pure part a shared library with native tests (also for aux Phase 10).
  - The NOR staging and previous-image slots, and the bootloader state
    records.
  - The STM32 OTA backend, and `fw-h723-package` with `package_fw.py` per
    target.
  - The runner and `bench_fw.py` updating over OTA.
- **Gate:** CI with `ci:full`, and `fw-h723-package` once locally on
  Windows (a new check). On the bench:
  OTA, CONFIRM, rollback after an unconfirmed boot, an interrupted
  transfer, a power cut during an install (it resumes at the next boot,
  D-71), and DFU recovery from an erased app.
- **Depends on:** M7. Parallel with M8 if the bench allows.

## M10 — STM32 TIM drivers and types on the H723

- **Scope:** `firmware/platforms/stm32/tim/` (PWM, encoder mode, servo
  pulses), written to also serve the F411 aux (D-6). Whichever of M10 and
  aux Phase 9 comes first writes it; the other builds on it. Then the
  `pwm_dir`,
  `quadrature` and `servo_pwm` backends with explicit units.
  - Shared timers with the interrupt-masked force (D-67), and the reworded
    rule in `firmware/components/CLAUDE.md` and the motor READMEs. Verify
    in RM0468 that OCxM isn't preloaded on general-purpose timers.
  - The H723's qualification for the standing pin approval: its first TIM
    runs under per-run approval, then the wording in `docs/bench.md` and
    the root `CLAUDE.md` (D-55, D-74).
- **Gate:** `fw-h723`, `native`, and `aux-f411` if it exists. On the bench
  (declared unconnected pins, unloaded): PWM and DIR levels and frequency
  measured in firmware, servo pulses, and one motor's force holding while
  another on the same timer releases; the qualification runs. The encoder
  loopback is a wired harness: each run asks first. An external scope check
  stays deferred (D-30).
- **Depends on:** M7, and M8's inventory entry.

## M11 — H723 buses

- **Scope:** `bus.i2c`, `imu.bno055`, `bus.spi` and `link.aux` on the
  H723, with an S3 aux devkit on SPI and I2C.
- **Gate:** `fw-h723`, `native`, `aux-native`. On the bench: BNO055 reads if
  wired, and the aux link cyclic on both buses with the S3 aux. These are
  wired harnesses: each run asks first, and the wiring is approved.
- **Depends on:** M10.

## M12 — Host allocation solver and `config plan`

- **Scope:** the solver in `libdrivelink` on the `hwcaps` checker (D-20):
  deterministic, minimal change, preferences, explanations. `pin: auto` and
  `unit: auto` in the declarative config file and `config plan` (D-24),
  offline against any shipped board (D-27). M4b1 left the pieces ready:
  `hwcaps::claimsFor` builds claims from params, and `LayoutChecker` checks
  incrementally in a caller's workspace. The host still has no pin needs
  (they stay off the wire and the host compiles no module table), so M12
  decides how the solver gets them for a device's types.
- **Gate:** `host-win`, `host-linux` as the PC allows, `native`. The solver
  tests cover the S3 and WeAct boards.
- **Depends on:** M4 promoted. Parallel with M6–M11.

## M13 — GUI pin pickers and auto-assign

- **Scope:** capability-filtered pin and unit pickers in the layout editor,
  and auto-assign with fixed choices locked. Unit params show peripheral
  names (MCPWM n, PCNT n, LEDC n, TIMn, I2Cn, SPIn) from the type needs M12
  brings; since M4b1 the editor shows the unit number, or "No unit".
- **Gate:** `host-win` (GUI tests and screenshots), `guide` if the guide
  shows them.
- **Depends on:** M12.

## M14 — H723 UART host link

- **Scope:** an STM32 UART transport on the link seam, the board YAML's
  UART link option, the link settings applying on that board, and the Pi
  UART deployment check.
- **Gate:** `fw-h723`, `native`, `host-win`. On the bench: the link over a
  USB-UART adapter (needs one; D-30).
- **Depends on:** M7.
