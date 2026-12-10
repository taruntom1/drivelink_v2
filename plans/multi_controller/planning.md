# Multi-controller support — Planning aid

A working document for the planning discussion. It lists every area that
must be settled before writing [design.md](design.md), roadmap.md and
status.md, and what each area still needs. Decisions go into
[decisions.md](decisions.md); this file only tracks the discussion. The facts were
in findings.md (commit `db17dff`, deleted after planning; its code-level facts are notes for later phases in status.md).

States: **decided** (every question answered), **partly** (some answered),
**open** (not yet discussed). The discussion went through the areas one at a
time. It ended on 2026-12-10 with every area decided (the non-goals in a
follow-up, D-61); the result is [design.md](design.md). The area notes below are the
agenda as it stood during the discussion. Where a later decision changed
one, decisions.md wins (for example, area F's device-side "auto" units were
dropped in D-23, and the paged platform describe of area H in D-29).

| Area | Topic | State | Decisions |
|---|---|---|---|
| A | Workflow and branching | decided | D-3, D-56 |
| B | Hardware, bench equipment and unverified facts | decided; facts checked in phases | D-1, D-30, D-39 |
| C | Repo layout and layering | decided | D-4 to D-7, D-40 |
| D | Platform abstraction boundaries (seams) | decided | D-31 to D-33, D-13 |
| E | Capability model and board description | decided | D-17, D-21, D-26, D-27, D-29, D-40, D-41 |
| F | Resource allocation: device planner and host solver | decided | D-12, D-18 to D-20, D-22 to D-24 |
| G | Build and runtime configuration, memory | decided; RAM plan in M6/M7 | D-13, D-41 |
| H | Wire protocol details | decided; encodings in M4 | D-8 to D-11, D-15, D-25, D-29, D-33, D-37, D-38, D-48, D-49 |
| I | Host link transports (USB CDC, then UART) | decided | D-2, D-35, D-36, D-52 |
| J | Firmware updates, bootloader and flash layout | decided | D-14, D-37, D-42, D-43, D-48 |
| K | Real-time, RTOS and safety on the H723 | decided | D-36, D-44 to D-46 |
| L | Module backends on the H723 and their order | decided | D-47 |
| M | Toolchain, vendor sources, checks and CI | decided | D-6, D-50, D-51 |
| N | Host tools, GUI, CLI and vdev | decided | D-24, D-52, D-54 |
| O | Bench and HIL with two kinds of main board | decided | D-53, D-55 |
| P | Test strategy | decided (design §15) | — |
| Q | Docs, guide and a new-target checklist | decided (roadmap M6) | — |
| R | Phases, sizes, gates and the `/multi-phase` skill | decided | D-59, D-60 |
| S | Later MCUs and boards, and non-goals | decided; guide timing open | D-57, D-58, D-61 |
| T | Independent review: open points | decided | D-65 to D-77 |

---

## A. Workflow and branching — decided

D-0a, D-3. Phases branch from `main` and open their PRs into `main`. Still
to fix in R: phase ids and branch names.

## B. Hardware, bench equipment and unverified facts — decided

Decided: the board is the WeAct MiniSTM32H723 (D-1).

Open:
- Is a SWD probe (ST-LINK V2/V3, J-Link or a CMSIS-DAP probe) on hand?
  Without one, debugging the H723 means ROM DFU, the console and counters only.
- A USB-UART adapter for the H723 console (and for the later UART link).
- Verify against primary sources and record in design.md:
  - RM0468 Table 15: the H723VG flash sectors and addresses, and the
    256-bit flash word with ECC.
  - The H723 RAM regions (DTCM, AXI SRAM, SRAM1–4, ITCM/AXI sharing).
  - The WeAct schematic: which external flash parts are wired to which pins
    (SPI NOR and OSPI), the USB-C wiring, the LED, the user key, and the
    pins the LCD, TF card and camera port use.
  - AN2606: the H72x ROM bootloader interfaces and pins (USB DFU, USART,
    I2C, SPI, FDCAN).
  - The pins that are pulled or driven at reset on the H723 (SWD/JTAG).
  - The ST-LINK VCP baud limits (UM2448 §14.2) apply only to a board with
    an ST-LINK; not needed for the WeAct.

## C. Repo layout and layering — decided

D-4 to D-7. Still to settle in D and M: what moves out of each component
into `platforms/esp_idf/`, and how the components' CMake files serve IDF,
native and the STM32 build (the aux "one CMake file, two builds" pattern
extended to three).

## D. Platform abstraction boundaries (seams) — decided

- The list of seams and who owns each:
  - `core_os` (tasks, timers, events, mutex, clock, KV, OTA, boot info,
    memory, atomics): a FreeRTOS backend shared by every FreeRTOS platform,
    or one per platform?
  - the host link transport (byte stream, RX hand-off, nonblocking TX);
  - the SPI and I2C master;
  - the motor, encoder and servo hardware (exists);
  - the IMU bus (exists) and the aux reset line (exists);
  - identity: the device id source and the build id.
- Removing IDF from shared headers: `core_os::Err` as a platform error,
  `diag.hpp` without `esp_err.h`/`esp_log.h`/`sdkconfig.h`, logging through
  a platform macro, `rtos_util` and `uart_comm` public headers.
- `rtos_util` (`StoppableTask`, `TaskTimer`): plain FreeRTOS, or does
  `TaskTimer`'s `esp_timer` need a platform timer?
- Which of these seam refactors land before the S3 move (C) and which after.

## E. Capability model and board description — decided

- One capability model for the main and aux boards: the aux
  `aux_common::Board` (pin table, pooled or fixed unit and channel, pools,
  limits, straps) generalised and moved into a pure shared library. Which
  library (`protocol/`, or a new one) and which namespace?
- The MCU (target) description versus the board description: peripherals and
  alternate functions come from the MCU, wiring and reserved pins from the
  board. Is the MCU table hand-written or generated from ST's data (the
  CubeMX XML, under its licence)?
- Pin names (`PA8`, `GPIO 4`) and how the S3 board file expresses the
  ESP32 pin matrix (pooled capabilities).
- Pin flags: reserved (flash, USB, SWD), used by the link, used by the
  board (LED, LCD), strap, unsafe at reset.

## F. Resource allocation: device planner and host solver — decided

Decided (D-12): a pure planner validates a layout's resources on the device
before reboot, and a host-side tool in `libdrivelink` solves an allocation
from the board's capabilities, keeping what the user fixed.

### Brainstorm

**The problem.** Inputs are:
- the board's capabilities: pins, each with the functions it can serve
  through which peripheral unit and channel; pool sizes; and constraints;
- the module instances with what each needs;
- the choices the user fixed.

The output assigns every pin param, plus the peripheral unit and channel
each one binds to. The constraints include:
- encoder A and B on channels 1 and 2 of one timer;
- channels of one timer sharing its frequency, so servos at 50 Hz don't
  share a timer with motors at 20 kHz;
- SDA and SCL from one I2C instance, and SCK/MOSI/MISO from one SPI;
- no outputs on unsafe-at-reset pins;
- no reserved, link or board-used pins;
- the ESP32 pin matrix, where any pin reaches any MCPWM, PCNT or LEDC unit
  and only the pool counts matter.

It is a small constraint-satisfaction problem: tens of instances and a few
hundred pin options.

**One rule set on both sides.** The device's check and the host's solver must
agree. So the capability model and the checker are one pure C++ library,
built into the firmware, `libdrivelink` and vdev. The solver is a search on
top of that checker: the host suggests, and the device stays the authority.

**What the host needs on the wire:**
- the pin table and pools (the platform describe, D-8);
- each type's needs, in a generic form so the host keeps no per-type code.
  Proposal: resource annotations on gpio params in `protocol/defs/`, such as
  `function: pwm_out`, `function: enc_a, group: enc`, `function: i2c_sda,
  group: bus`. The generator carries them into the descriptors.

**Binding peripherals.** On STM32 a pin and its alternate function fix the
unit (PA8 AF1 is TIM1_CH1), but some pins reach several units (PA0: TIM2_CH1
or TIM5_CH1). Options:
- pins only, with the shared planner deriving units deterministically from
  the whole layout;
- explicit `unit` params (auto by default) next to the pins.

**The solver:**
- a backtracking search with propagation, most-constrained instance first;
- deterministic, so the same input always gives the same result;
- minimal change, so an existing assignment isn't reshuffled when one
  instance is added;
- preferences: group equal-frequency channels, leave scarce pins free;
- on failure, an explanation such as "no timer left with 2 encoder
  channels; TIM3 is used by servo 2 at 50 Hz".

Alternatives: an external solver (OR-Tools CP-SAT, a large dependency), or a
solver that runs on the device behind a PLAN command.

**User surface:**
- declarative config (#219): `pin: auto` in the config file, and a
  `config plan` that fills it in from the device's or vdev's platform
  describe;
- in the GUI, an "auto-assign" in the layout editor with fixed pins locked;
- offline planning against a saved platform describe, or vdev started with a
  board's tables.

Open questions: see the current question round; the answers go into
decisions.md.

## G. Build and runtime configuration, memory — decided

Decided: per-target and per-board headers on the STM32 (D-13).

Open:
- Factory layouts per target and board (the S3 factory layout today, a
  WeAct one).
- The H723 RAM plan: which regions hold task stacks, DMA buffers (not DTCM
  for most DMA), the capture ring (no PSRAM: AXI SRAM size), and the core's
  RAM estimate per target.
- Payload and queue sizes on the H723.

## H. Wire protocol details — decided

Decided: D-8 to D-11, D-15 (one bump to core v13).

Open:
- The exact GET_INFO fields and the platform describe's paging and
  encoding. Is it shared with the aux `PinEntry`/`Capability` encoding (one
  codec in `protocol/`)?
- The MCU kind enum: one registry for main and aux (`McuKind` today is
  aux-only).
- Board ids: a registry in `protocol/defs/`, or a string?
- The OTA image identity: a DriveLink app descriptor in every image (magic,
  format, MCU, board, version, build id, ELF SHA), found by magic in the
  first few KB on both platforms? The running hash and the OTA error field
  made platform-neutral.
- The link settings in `system.yaml` (UART pins and baud) for a USB CDC
  link: per transport, or hidden when the link is USB?
- The GUI's "GPIO n" label becomes the pin name from the platform describe.

## I. Host link transports — decided

Decided: USB CDC first, UART later (D-2).

Open:
- The USB device stack: TinyUSB (MIT, portable to other MCUs) or ST's USB
  device middleware (ST licence), pinned in `vendor/`.
- VID:PID: ST's CDC example ID `0483:5740` for development, or an own one
  (for example from pid.codes)? The agent's discovery and naming (`stm32-*`).
- USB behaviour: what disconnect, suspend and the DTR line mean for the link
  and for arming (today only the host watchdog and the link-loss rules
  disarm).
- Time sync over USB full speed (1 ms frames): is the time ping's accuracy
  still within its contract?
- The console: where logs go on the H723 (a USART through a USB-UART
  adapter, or a second CDC interface).

## J. Firmware updates, bootloader and flash layout — decided

Decided: our own bootloader, the app in internal flash, staging and KV on
external SPI NOR, ROM DFU as recovery (D-14).

Open:
- The bootloader's scope: install, rollback and confirmation counting only,
  with no link (the app receives the OTA)? A pure part shared with the aux
  bootloader (aux Phase 10)?
- The KV store on SPI NOR: our own log-structured store behind
  `core_os::KvStore`, or a vendored one (littlefs, BSD)?
- The image format, the packaging per target (`package_fw.py`) and the
  first flash (dfu-util through ROM DFU, from `bench_fw.py`).
- The guide's web flasher stays S3-only for now?

## K. Real-time, RTOS and safety on the H723 — decided

- The FreeRTOS tick (the firmware rule says 10 ms ticks), interrupt priority
  limits, the FPU in tasks, and the M7 D-cache and MPU with DMA.
- The high-resolution clock and timers behind `core_os` clock and
  `TaskTimer` (a TIM or DWT, 64-bit µs).
- Crash handling: fault handlers, a crash record in RAM that survives reset,
  the bench crash command, and the independent watchdog (IWDG).
- Outputs at reset and until configured, emergency stop and DISARM on link
  loss. Same safety rules, new implementations; any rule change is asked
  first.

## L. Module backends on the H723 — decided

- Which types the first bring-up supports: `mock`, `pwm_dir` (TIM PWM and
  GPIO), `quadrature` (TIM encoder mode), `servo_pwm`, `imu.bno055` (I2C),
  `bus.spi`, `bus.i2c` and `link.aux`, and in what order.
- The TIM drivers shared with the F411 aux (D-6).

## M. Toolchain, vendor sources, checks and CI — decided

Decided: one pinned Arm toolchain and one `vendor/` tree, shared with
`aux-f411` (D-6).

Open:
- The `vendor/` layout: CMSIS core, CMSIS device H7 (and F4 later), the
  LL/HAL drivers per family, the FreeRTOS kernel and the USB stack. Each is
  pinned and untouched and gets a notices entry.
- The checks: `fw-h723` (zero warnings), native tests of the STM32 pure parts
  and board files (in `native`, or a new check), and how `fw`/`fw-nolog`
  change after the S3 move.
- The CI job: an Ubuntu container with a `tools/setup_linux.sh` `arm`
  profile, plus a version-checked Windows install.

## N. Host tools, GUI, CLI and vdev — decided

- `host/agent/src/ports.cpp` discovery, `tools/bench_fw.py`,
  `tools/package_fw.py`, `tools/dev.py` tasks, `tools/jtag.py`,
  `tools/version.py`.
- GUI: platform info, pin names, pin pickers filtered by capability, and the
  auto-assign (F).
- CLI: platform info output and `config plan` (F).
- vdev: emulate a chosen board's platform describe (`--board weact_mini_h723`)
  so host and conformance tests cover a second platform without hardware.

## O. Bench and HIL with two kinds of main board — decided

- The bench inventory (`docs/bench.example.toml`): several main boards,
  each with a kind, a flash method, ports and declared unconnected pins.
- Flashing per kind in the runner, and the lock.
- The descriptor-driven conformance suite on the H723.
- The standing pin approval for the H723's declared unconnected pins.
- The nightly in drivelink-hil-ops covering both boards.
- The hardware checklist's board state for the H723.

## P. Test strategy — decided

Native tests for the planner, the board tables and the bootloader's pure
part; host tests for the solver; vdev with a second board; HIL on both
boards.

## Q. Docs, guide and a new-target checklist — decided

`docs/protocol/` for v13, a `docs/adding-a-target.md` (like
`adding-a-module.md`), READMEs for the new platform and target, and whether
the guide mentions the H723 before it is released.

## R. Phases, sizes, gates and the skill — decided

The phase list with scope, gate and dependencies; the order relative to
aux Phase 9 (who adds the toolchain); a `/multi-phase` skill like
`aux-phase`.

## S. Later MCUs and boards, and non-goals — decided

Which MCU could come next (STM32G474, an ESP32-P4, the RP2350 as a main
controller), what the capability model must already allow for them, and
what this line won't do.

## T. Independent review — decided

An independent reviewer checked the finished plans against the code. Its
clear-cut fixes went straight into the plans; its open points were decided
as D-65 to D-77: no release until the line is done, the versions that bump,
shared STM32 timers with an interrupt-masked force, aux units in CONFIGURE,
no v12 layout migration, an explicit LEDC timer, the minimal loader, the
DFU client, the detach test, the timing of the H723 pin qualification, the
interim USB ID, notices per image, and M1's dependency on the CI-gate PR.
