# Multi-controller support — Status

[Design](design.md) · [Roadmap](roadmap.md) · [Decisions](decisions.md) ·
[Findings](findings.md) · [Planning aid](planning.md). Each phase is a PR
into `main` from `multi_controller-phase-<id>`, branched from `main`. The
exception is the M4 sub-phases: they are PRs into the short-lived
`multi_controller-v13` branch, which is promoted into `main` once (D-56).
The `multi_controller` branch carried only the planning PR.

States: planned, in progress, in review, merged. A phase split into
sub-phases gets one row per sub-phase.

| Phase | Scope | State | PR |
|---|---|---|---|
| M0 | Plans: findings, decisions, design, roadmap, status, `/multi-phase` skill | in review | [#223](https://github.com/drivelinkorg/drivelink_v2/pull/223) |
| M1 | S3 project move and symmetric check names | planned | |
| M2 | Platform layer on the S3 (behaviour-neutral) | planned | |
| M3 | `hwcaps`: library, generators, boards | planned | |
| M4a | v13: identity, errors, system commands | planned | |
| M4b | v13: explicit units, type needs, device checker, aux HELLO | planned | |
| M4c | v13: app descriptor, OTA identity, structured diagnostics | planned | |
| M4 promote | `multi_controller-v13` → `main` | planned | |
| M5 | Retire the S3 console | planned | |
| M6 | Arm toolchain, `vendor/`, H723 skeleton, `fw-h723` | planned | |
| M7 | H723 core bring-up (USB CDC, KV, watchdog, crash record) | planned | |
| M8 | Bench and HIL with two main boards | planned | |
| M9 | H723 bootloader and OTA | planned | |
| M10 | STM32 TIM drivers and types on the H723 | planned | |
| M11 | H723 buses | planned | |
| M12 | Host allocation solver and `config plan` | planned | |
| M13 | GUI pin pickers and auto-assign | planned | |
| M14 | H723 UART host link | planned | |

## Decisions

Every decision is logged with its id in [decisions.md](decisions.md) (D-0a
to D-61, 2026-12-10). The most consequential:

- **Three layers** (platform, target, board), with the S3 project moved to
  `firmware/targets/esp32s3/` and one STM32 platform shared with the F411
  aux (D-4 to D-7).
- **`hwcaps`**, a new shared library of MCU tables (generated from ST's
  open pin data), board YAML and a checker. The host ships it (D-17, D-21,
  D-26, D-27, D-40, D-41).
- **Explicit pins and units on the device**, which only checks; a host
  solver and `config plan` fill in "auto" (D-19, D-20, D-22 to D-24).
- **Types self-described, hardware identified** by board id and table hash
  (D-29).
- **One wire bump to v13** on a short-lived branch (D-15, D-56).
- **USB CDC first, a new safety rule that a USB detach DISARMs, no text
  console on either MCU** (D-2, D-36, D-38).
- **H723 updates:** our own install-and-rollback bootloader, staging and
  littlefs on external NOR, ROM DFU recovery through a reboot-to-loader
  command (D-14, D-37, D-42, D-43).

## Handoffs

One short note per finished phase or sub-phase: what later phases can now
use (with links to the READMEs), known limits, and deviations from the
design.

**M0 (plans).** The design, the roadmap, this status file, the decision log
and the `/multi-phase` skill. Nothing to build on yet.

## Notes for later phases

- **All phases.** Nothing in the repo may be named `aux`, with or without
  an extension: Windows reserves the name. Never use a bare `git stash` in
  worktrees.
- **All phases.** Aux Phases 9–12 and HIL C1–E also PR into `main`. Expect
  conflicts with them in `tools/validate.py`, `docs/bench.md`, `host/test/`
  and `aux_controller/`. M1's path move touches nearly everything, so land
  it while few PRs are open, and tell the user before starting.
- **M1.** drivelink-hil-ops names firmware paths and check names. Open its
  PR alongside and merge them together, so the nightly doesn't break.
- **M2.** `aux_controller/targets/esp32s3/CMakeLists.txt` pulls
  `firmware/components/motor_hal`, `rotary_encoder_hal`, `servo_hal`,
  `rtos_util`, `pid`, `cascade` and `velocity_estimator`. Moved paths must
  be updated there, and `aux-s3` is in the gate.
- **M3.** The ESP32-S3 pins today: GPIO 0–48, none at 22–25; reserved 19/20
  (USB) and 26–37 (flash and PSRAM); UART0 on 43/44 is never a module pin
  (`core/gpio_policy.hpp`). The S3 board's YAML must reproduce exactly this
  allowed set, or M3 stops being behaviour-neutral.
- **M3, M4b.** The aux model being replaced:
  - `aux_common::Board` (`aux_controller/common/include/drivelink/aux_common/board.hpp`)
    with `checkBoard()` and `checkConfigure()`;
  - HELLO's `PinEntry`/`Capability` (`protocol/include/drivelink/protocol/aux_link/session.hpp`);
  - `PeripheralKind` (`aux_link/channels.hpp`).
- **M4a.** The S3's ROM download-mode entry for reboot-to-loader must not
  break the USB-Serial-JTAG port the bench uses for esptool. Check how the
  bench reconnects afterwards.
- **M4b.** S3 pools today assign units dynamically at start (`pcnt_pool`
  `kMaxUnits = 4`, `ledc_pool` 8 channels and 4 timers, `mcpwm_pool` 6
  operators). With explicit units they check the layout's choice instead.
- **M4c, M5.** The A3 stack gate reads stack marks from COM4 with
  `diag.stack_log_s` at 1 s (`docs/bench.md`, `host/test/bench/console.py`),
  and `test_loop_affinity.py` reads placement from the console. Both move to
  the link in M4c, before M5 removes the console.
- **M6.** No Arm toolchain, STM32CubeProgrammer, OpenOCD or dfu-util was
  installed on the PC on 2026-12-10, and `vendor/` didn't exist. Whichever
  of M6 and aux Phase 9 lands first adds the toolchain and `vendor/` (D-6).
  The other builds on it.
- **M7.** Without a probe, a fault before USB enumerates shows only as the
  LED code. Write the crash record and blink the code before USB starts.
- **M7, M9.** The WeAct board entered ROM DFU (`0483:DF11`) with BOOT0 held.
  Reboot-to-loader needs the H72x system-memory address from AN2606
  (unverified).
- **M8.** HIL design §6 has one main board and one lock today
  ([HIL design](../hil_automation/design.md)). The inventory change touches
  `host/test/bench/inventory.py` and its tests.
- **M9.** Aux Phase 10 also needs a bootloader. Its pure part (image
  checks, slot state machine) is shared (D-42). Whichever phase comes first
  writes it.
- **M10.** Aux Phase 9's F411 timers use the same TIM driver (D-6).
