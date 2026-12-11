# Multi-controller support — Design

Status: planned with the user on 2026-12-10. The facts it rests on were
gathered in findings.md (commit `db17dff`, deleted after planning; its code-level facts are notes for later phases in status.md). Every decision, with its id (D-n), is in
[decisions.md](decisions.md). This file holds the result, and the decision
log holds the history. Phases are in [roadmap.md](roadmap.md) and progress
in [status.md](status.md). [planning.md](planning.md) was the discussion's
agenda.

---

## 1. Problem and goals

The main-controller firmware runs only on the ESP32-S3. DriveLink should run
on more MCUs, starting with the **STM32H723** on a WeAct MiniSTM32H723 board
(D-1). Goals:

- **One model, many MCUs.** Core, module logic, the wire library and the
  host stay shared. An MCU adds a platform backend, a target project and
  board data, never a fork of core.
- **Capability-based.** What an MCU and a board can do (pins, alternate
  functions, peripheral units and channels, reserved pins) is data in one
  shared library, `hwcaps`. Both the device's layout check and the host's
  allocation solver read the same rules.
- **Explicit allocation on the device.** A layout names every pin and
  peripheral unit, and the device only checks. The host helps choose them
  (D-23).
- **No regressions on the S3 at release.** Nothing is released from `main`
  until this line is done (D-65), so the bar is the released result; in
  between, CI and the bench must pass. The S3 refactors are
  behaviour-neutral, and the behaviour changes that remain (explicit units,
  no console) are phases of their own.
- **Correct first, written once.** The user's priorities are correctness
  and minimal rewrites (D-65): no interim code that a later phase replaces.
- **Ready for the next MCUs.** The layering and capability model already
  allow for the STM32G474, the RP2350 as a main controller, other ESP32s
  such as the P4, and the dual-core STM32H745/H755 (D-57).

## 2. Decisions in brief

| Topic | Decision | Ids |
|---|---|---|
| Workflow | Every phase PRs into `main`. The v13 wire sub-phases alone use a short-lived `multi_controller-v13` branch, promoted once. | D-3, D-56 |
| Board | WeAct MiniSTM32H723 (STM32H723VGT6): USB-C on the MCU's own USB, no debugger | D-1 |
| Stack | FreeRTOS + ST LL/HAL, CMake + arm-none-eabi on the H723; ESP-IDF on the S3 | D-0b |
| Layers | Platform (SDK family), target (one MCU line), board (data) | D-4, D-7 |
| S3 project | Moves to `firmware/targets/esp32s3/` early, with symmetric check names | D-5, D-51 |
| STM32 code | One `firmware/platforms/stm32/`, shared with the F411 aux | D-6 |
| Capabilities | The `hwcaps/` library: MCU tables generated from ST's open pin data, board YAML with a generator, a registry of MCU kinds and board ids | D-17, D-21, D-26, D-40, D-41 |
| Allocation | Explicit pins and units on the device, which only checks; sub-resources follow 1:1, except the S3's explicit LEDC timer. The aux CONFIGURE carries units too. A host solver in `libdrivelink` with `config plan` comes first, the GUI later. No v12 layout migration. | D-12, D-19, D-20, D-22–D-24, D-68–D-70 |
| Timer sharing | STM32 channels share a timer at one frequency; force uses an interrupt-masked read-modify-write (a reworded safety rule) | D-67 |
| Self-description | Types stay self-described. Hardware is identified (board id and table hash), not described; the host ships `hwcaps`. | D-27, D-29 |
| Wire | One bump per protocol in one phase: core 13, diag 4, agent 4, the aux link's next version | D-8–D-11, D-15, D-25, D-33, D-37, D-38, D-48, D-49, D-66 |
| Seams | A shared FreeRTOS `core_os` part; the link layer split from byte transports; portable errors | D-31–D-33 |
| Host link | USB CDC first (TinyUSB), UART later. A USB detach DISARMs at once. | D-2, D-35, D-36 |
| Console | None on either MCU; automation data moves onto the link | D-38 |
| Build config | Per-target and per-board headers on the STM32; Kconfig stays on the S3 | D-13 |
| Updates | H723: a minimal loader from M6, grown in M9 into our own install-and-rollback bootloader; the app in internal flash, staging and littlefs KV on external SPI NOR; ROM DFU as recovery through STM32CubeProgrammer; a reboot-to-loader command | D-14, D-37, D-42, D-43, D-71, D-72 |
| RTOS | 10 ms tick, IWDG with a supervisor, caches on with non-cacheable DMA RAM | D-44–D-46 |
| Backends | Core bring-up, then TIM types, then buses | D-47 |
| Vendor | Committed untouched with a manifest | D-50 |
| Host tools | Own USB strings, the UID as serial, a pid.codes test PID until our own; vdev `--board` | D-52, D-54, D-75 |
| Bench | One lock per main board; the standing pin approval extends to the H723 after qualification in M10; the detach rule tested from the host side | D-53, D-55, D-73, D-74 |
| Debugging | No SWD probe up front; `debugprobe` on a Pico-class board only if bring-up stalls | D-30, D-39 |

## 3. Layering and repository layout

Code changes at three levels (D-4, D-7):

| Layer | Differs by | Holds |
|---|---|---|
| **Platform**: SDK family | OS glue, build system, drivers per peripheral IP | `core_os` backends that are not shared FreeRTOS code, byte transports, PWM/encoder/servo/bus drivers, KV and OTA backends, module hardware backends |
| **Target**: one MCU line (one reference manual) | memory map, linker, startup, clocks, flash programming, reserved pins | the buildable project, its config headers or sdkconfig, `main` |
| **Board**: data only | wiring | pin overlay, link transport and pins, external flash, LED, default layout (in `hwcaps/boards/`) |

```
firmware/
  components/           platform-neutral: core, core_os interfaces (+ native and
                        shared freertos backends), link (pure link layer), diag,
                        pid, cascade, velocity_estimator, module logic (mod_*)
  platforms/
    esp_idf/            IDF backends: core_os (clock, timers, NVS KV, ESP OTA,
                        boot info, memory), UART transport, motor_hal (MCPWM),
                        rotary_encoder_hal (PCNT), servo_hal (LEDC), SPI/I2C
                        master, module hardware backends (today's src/idf/)
    stm32/              FreeRTOS + LL backends, grouped by peripheral IP: core_os
                        (TIM/DWT clock, timers, littlefs KV, staged OTA, boot info,
                        crash record), usb_cdc/ (TinyUSB), tim/ (PWM, encoder,
                        servo), i2c_v2/, spi_h7/, flash_h7/, nor/, gpio/
  targets/
    esp32s3/            the IDF project, moved from firmware/: CMakeLists, main/,
                        sdkconfig.defaults, partitions.csv, Kconfig glue
    stm32h723/          CMake project: toolchain file, linker scripts (app and
                        bootloader), startup, clocks, FreeRTOSConfig.h,
                        target_config.hpp, main, bootloader/
  test/native/          as today
hwcaps/                 shared pure library (§5): include/, defs/ (registry),
                        mcus/ (generated MCU tables), boards/ (board YAML and
                        its generated data), test/
vendor/                 untouched third-party sources + MANIFEST (§10)
aux_controller/         unchanged layout; its board data moves to hwcaps/boards/
```

- **STM32 families share at the peripheral-IP level.** The general-purpose
  timers are the same IP on F4, G4 and H7, so `platforms/stm32/tim/` serves
  the H723 main and the F411 aux (D-6). SPI, I2C and USART use a newer IP on
  H7 and G4 than on F4, and flash programming differs per family; those get
  one driver per IP version, all under `platforms/stm32/`. The backend is chosen by the sources CMake lists,
  never by `#ifdef` (the existing component rule).
- **A target is one reference-manual line.** `targets/stm32h723/` builds any
  RM0468 part (H723/H725/H733/H735). The board names the exact part (flash
  size, package), and the linker's memory sizes come from it (D-7).
- **CMake serves three builds.** The aux "one CMake file, two builds"
  pattern grows to three: a shared component's `CMakeLists.txt` registers an
  IDF component under `ESP_PLATFORM` and a plain static library otherwise.
  The S3 project, the native tests, vdev and the STM32 target all list the
  same files. A platform's backend libraries are linked in by the target
  that uses them.
- **Module hardware backends** (today `mod_motor/src/idf/motor_hw_idf.cpp`
  and the like) move under `platforms/<platform>/`, so `components/mod_*`
  holds only pure logic. Phase M2 makes the exact map.
- The S3 move (M1) changes paths and validation check names. Tools, CI jobs,
  VS Code tasks, docs and bench scripts follow the move. The private nightly
  invokes `tools/hil.py` from the commit it tests (D-78).

## 4. Platform seams

| Seam | Today | Change |
|---|---|---|
| `core_os` | IDF and native backends | A **shared FreeRTOS backend** (tasks, mutex, events, queues; core affinity through a small platform hook) used by IDF and STM32. Clock, one-shot timers, KV, OTA, boot info, memory and atomics are per platform (D-31). |
| Host link | `uart_comm` mixes Scanner framing, dispatch and the IDF UART driver | A **pure link layer** in `components/link/` owns the RX and TX workers, Scanner framing, callback registry, stream slots, nonblocking TX queues and counters. Its **byte-transport seam** supports IDF UART, STM32 USB CDC and later STM32 UART (D-32, D-79). `core_link.cpp` calls the shared link and queue APIs. |
| SPI and I2C master | `bus.spi`/`bus.i2c` were whole IDF classes; `SPI2_HOST`/`SPI3_HOST` hard-coded | Separate master interfaces under the pure `hardware_bus_logic`. The auxiliary bus and BNO055 share the I2C backend and port claim pool (D-80). |
| Motor, encoder, servo | `PwmDirOutput`, `QuadratureCounter`, servo `hardware.hpp` | Kept; STM32 backends on the shared TIM drivers |
| IMU bus, aux reset line | exist | Kept; the IMU bus loses its 48-pin and port-0/1 limits (checked by `hwcaps` instead) |
| Identity | eFuse MAC and `esp_app_desc` read in `core_link.cpp` | A platform identity source: a device id of up to 16 bytes (MAC on the S3, the 96-bit UID on the H723), the build id from the app descriptor (§8.1) |
| Errors | `core_os::Err` carries `esp_err_t`; callers compare with `ESP_OK` | A **portable error category** plus the raw platform code (D-33) |
| Shared headers | `diag.hpp`, `rtos_util` and `uart_comm` include IDF headers and `sdkconfig.h` | Platform-free; logging goes through a platform macro until the console is retired (§13) |
| Pin policy | `core/gpio_policy.hpp` S3 masks; `link_settings.cpp` checks `kEsp32s3Allowed` | Removed: the board's `hwcaps` table decides (§5) |
| Pools | fixed counts in `pcnt_pool`, `ledc_pool`, `mcpwm_pool`; dynamic claims | Units come from the layout (D-23); pools take explicit units only and check them against `hwcaps` (D-68) |
| Build config | Kconfig into `CoreConfig` (`core_config_idf.cpp`) | The STM32 fills `CoreConfig` from constexpr target and board headers plus CMake options for build features (D-13) |

`rtos_util` (`StoppableTask`, `TaskTimer`) stays the only way to make tasks
and fixed-rate loops. On the STM32, `TaskTimer` and the 64-bit µs clock run
from a hardware timer that owns no pins (D-44).

## 5. Capabilities: `hwcaps`

`hwcaps/` is a new top-level, pure C++20 library: namespace
`drivelink::hwcaps`, CMake package `drivelink_hwcaps`, with a `package.xml`
for the ROS build (D-17, D-21). The firmware, `libdrivelink`, vdev and the
aux targets build it. It holds:

- **The registry** (`hwcaps/defs/registry.yaml`): MCU kinds (one enum for
  main and aux, replacing the aux-only `McuKind`) and board ids.
- **MCU tables**, generated (D-26). For STM32 they come from ST's
  `STM32_open_pin_data`, pinned untouched in `vendor/` (licence to confirm,
  BSD-3-Clause expected). The generator lives under `tools/`, its outputs are
  committed, and `gen` checks them. Each table lists every pin with its name
  (`PA8`), its alternate functions and the peripheral unit and channel each
  reaches (TIM1_CH1 on AF1). The ESP32-S3 table is hand-written: its GPIO
  matrix makes MCPWM, PCNT and LEDC **pooled** (any pin, any unit, limited by
  count).
- **Board files**, YAML with a generator (D-40, D-41). One file per board,
  main and aux, in `hwcaps/boards/`: the part, a pin overlay (reserved:
  flash, USB, SWD; used by the board: LED, LCD, TF card; strap; unsafe at
  reset; labels), the link transport and pins, external flash, the LED, and
  the default (factory) layout. The generator emits pure C++ data, the
  **table hash** (over the registry, the MCU table and the board) and the
  pin tables for the docs.
- **Type needs** (D-18, D-29): gpio params in `protocol/defs/` gain a
  `function` and an optional `group`, for example `pwm_out`, `gpio_out`,
  `enc_a`/`enc_b` with group `enc`, or `i2c_sda`/`i2c_scl` with group
  `bus`. Params that set a peripheral's frequency are marked too. The
  generator emits these as `hwcaps` data on both sides, not into the
  descriptors.
- **The checker**: given a board, the registered types' needs and a layout,
  it accepts the layout or names the first conflict with a specific detail.
  It checks pin existence and flags, function reachability, group
  coherence (encoder A and B on one timer, SDA and SCL on one I2C), unit
  exclusivity (an encoder owns its timer), shared timer frequency (a 50 Hz
  servo can't share a timer with a 20 kHz motor; on the S3, the channels on
  one LEDC timer), and pooled counts. It is bounded and allocation-free, so
  the device runs it at layout validation.

**Shared timers and force** (D-67). On the STM32 any channels may share a
timer at one frequency, motors included. The force bits of two channels sit
in one CCMR register, so the TIM driver changes them only with an
interrupt-masked read-modify-write (PRIMASK, a few cycles); on a
single-core MCU nothing can interleave, and one output's release can't undo
another's force. `write()` touches only the channel's CCRx and the DIR
pin's BSRR. MOE covers a whole timer and GPIO MODER covers 16 pins, so
neither is a per-channel force. On the S3 each motor keeps its own MCPWM
operator, since the IDF driver's read-modify-write isn't atomic.

**Units are explicit** (D-19, D-23). Types that use a peripheral gain
`unit` params next to their pins (a timer, an I2C or SPI instance, an MCPWM
operator, a PCNT unit, an LEDC channel and LEDC timer). Sub-resources
follow 1:1 and are not units: the STM32 channel and alternate function from
the pin and the unit, the MCPWM timer and group from the operator. The
S3's LEDC timer is the exception, an explicit `ledc_timer` param, because
four timers serve eight channels (D-70). A unit param is named `unit`,
carries the `HwUnit` item flag, and is annotated `unit_of:` with the pin or
group it serves; `0xFF` means none and is refused where a unit is needed
(D-86, D-87, D-90). The device never picks a pin or a
unit. On the S3 this replaces today's dynamic pool claims, so S3 layouts and
its factory layout gain unit values in v13. A saved v12 layout falls to the
factory layout at v13, like every earlier bump; there is no migration
(D-69).

**The host solver** (D-20, D-24) lives in `libdrivelink` on top of the
checker. It is a backtracking search, most-constrained instance first, and:
- deterministic: the same input always gives the same result;
- minimal-change: the current assignment is kept when it can be;
- guided by preferences: group channels of equal frequency on one timer and
  leave scarce pins free;
- explanatory: a failure names the conflict, for example "no timer left
  with two encoder channels; TIM3 is used by servo 2 at 50 Hz".

`pin: auto` and `unit: auto` exist only in the host's declarative config
file. `config plan` fills them in against the connected board's tables, or
a board named offline, since the host ships every board (D-27), and writes
the result. The GUI's capability-filtered pin pickers and auto-assign come
later (M13).

**The aux** moves onto `hwcaps` too (D-25). `aux_common::Board` becomes
`hwcaps` data, and the aux HELLO names its board id and table hash instead
of carrying a pin table (D-29). Its CONFIGURE records carry explicit units,
and `kAnyUnit` goes (D-68). Both change in one aux link version bump.
DriveLink's `link.aux` node checks aux pin and unit choices with the same
checker.

## 6. Wire protocol: core v13

One phase (M4, as sub-phases on `multi_controller-v13`) makes every change
below and bumps each protocol whose bytes change once (D-15, D-56, D-66):
core to **v13**, diag to **v4** (item 5), agent to **v4** (item 1: its
device and Online records carry the device id), and the aux link to its
next version (item 11). Firmware,
`libdrivelink`, the CLI, the agent, the GUI, ROS, vdev, the Python HIL
reference and `docs/protocol/` change in the same promote.

1. **GET_INFO identity** (D-8, D-29). New fields: MCU kind, core count,
   board id, `hwcaps` table hash and link transport. The fixed 6-byte
   `device_id` becomes a length-prefixed id of up to 16 bytes (the S3 MAC;
   the H723's 96-bit UID). There is **no** platform describe: the host looks
   the board up in its own `hwcaps` copy. An unknown board or hash can still
   connect and operate, but the host refuses pin planning for it.
2. **Registered types only** (D-11). Describe serves the types the target
   registers, and the descriptor hash covers that set, so it differs per
   target.
3. **Loop placement** (D-10). The `core` enum stays; layout validation
   refuses `core_1` on a single-core MCU with its own detail. Factory
   layouts are per board.
4. **Explicit units and the device checker** (D-12, D-19, D-23). `unit`
   params on peripheral types; layout validation runs the `hwcaps` checker
   in place of the 64-bit pin mask, with a detail per conflict kind. Pin
   params stay `u8` (STM32 `port << 4 | pin` up to 0xAF, 0xFF none), and
   their meaning is the board's pin table (D-9). The GUI shows pin names
   from `hwcaps`, not "GPIO n". Defs descriptions stop naming S3 counts.
5. **Portable errors** (D-33). The diag record's `esp_err i32` becomes an
   error category (`u8`: ok, fail, no_mem, invalid_arg, invalid_state,
   timeout, busy, not_found, not_supported, io, defined in `protocol/defs/`)
   plus the raw platform code (`i32`): diag wire v4. `imu.md` follows. M4c
   applies the same categories to the OTA error body (D-102).
6. **App descriptor and OTA identity** (D-48). See §8.1. OTA stops assuming
   the ESP image: the running hash is the descriptor's ELF SHA-256, the
   slot capacity is reported per target, and an image whose MCU or board
   differs from the device's is refused, by the host and by the device.
7. **Reboot to loader** (D-37). A system command, refused while armed, that
   reboots into the ROM loader: ROM USB DFU on the H723, ROM download mode
   on the S3.
8. **Structured diagnostics** (D-38). A core read of per-task stack marks
   and loop placement; the last crash or reset record (reason, the task,
   fault data), kept across reset and reported after boot. These replace
   what the bench reads from COM4 today.
9. **Link settings on a USB link** (D-49). The UART link params stay in the
   system type. On a USB link the device refuses changes to them with their
   own detail, and the GUI and CLI hide them.
10. **USB link loss** (D-36). A new link-loss diag for a USB detach, bus
    reset or suspend (§7).
11. **The aux link** (D-25, D-68). HELLO carries the board id and table
    hash in place of the pin table, and CONFIGURE records carry explicit
    units. The aux link version bumps.

## 7. Host link transports

- **USB CDC first, UART later** (D-2). The H723's own USB (OTG with its
  internal full-speed PHY) carries the link through **TinyUSB** (D-35),
  pinned in `vendor/`. The H723 UART link is phase M14, on the same
  transport seam.
- **USB identity** (D-52, D-75). Manufacturer "DriveLink", a product string
  naming the board, the UID as the serial string, and a pid.codes test PID
  until our own pid.codes ID (`1209:xxxx`) is granted, applied for before
  the first release; never another vendor's VID. The agent and the udev
  rules match the strings and the CDC interface as well as VID:PID, and the
  agent names devices by board (for example `h723-<id>`).
- **A new safety rule** (D-36): a USB detach, bus reset or suspend
  **DISARMs at once** and raises a link-loss diag, without waiting for the
  host watchdog. DTR is ignored. The WeAct board is USB-powered, so the
  bench tests the rule from the host side: the PC disables the board's USB
  device and the board must DISARM on the suspend or reset it sees. A true
  VBUS detach stays a deferred check (D-73).
- **Time sync over USB.** USB full speed has 1 ms frames. The S3 link
  already crosses USB full speed on the host side (the bench's CH343
  bridge), so what is new is the device's own CDC path. M7 measures the
  time ping's error over CDC against its contract in
  [time.md](../../docs/protocol/time.md). If it falls outside, M7 stops and
  asks; the fallback is to bring the UART link (M14) forward.

## 8. Firmware updates

### 8.1 App descriptor

Every app image (S3, H723, later aux targets) embeds one **DriveLink app
descriptor**: magic, format version, MCU kind, board id, `hwcaps` hash,
firmware version, build id and ELF SHA-256. It is found by its magic in the
image's first 4 KB on every platform (D-48). The host, the device and the
H723 bootloader read it. On the S3 the ESP image checks remain as an extra
layer. `protocol/include/drivelink/protocol/ota_image.hpp` and
`host/libdrivelink/src/ota.cpp` become platform-neutral.

### 8.2 ESP32-S3

Unchanged apart from the descriptor: two 4 MiB OTA slots, NVS, rollback.

### 8.3 STM32H723 (D-14, D-42, D-43)

~~**Proposed layout. Unverified; check it against RM0468 and the WeAct
schematic in M6.**~~ Memory base addresses verified against `stm32h723xx.h` (`v1.10.8`) and the WeAct V1.2 schematic ([phase-m3b.md](phase-m3b.md), [phase-m6.md](phase-m6.md)); board option-byte readback (`TCM_AXI_SHARED`, `BOOT_ADD0`, `RDP`, `IWDG1_SW`) verified on hardware in M6.

| Where | What |
|---|---|
| Internal flash, sector 0 (128 KB) | Our loader (minimal from M6), the bootloader from M9 |
| Internal flash, sectors 1–7 (896 KB) | The running app |
| External SPI NOR (8 MB) | Staging slot, previous-image slot (rollback), bootloader state records, littlefs KV region |

- **A minimal loader from M6** (D-71). It checks a magic word in no-init
  RAM and, if set, clears it and enters ROM DFU before it starts anything
  (the IWDG included); otherwise it jumps to the app in sector 1.
  Reboot-to-loader sets the magic word and resets, so the ROM never runs
  under a started watchdog. The app is linked at sector 1 from the start,
  and M9 grows this loader rather than replacing it.
- **The bootloader only installs and rolls back.** It has no link and no
  USB. It validates the staged image (SHA-256, descriptor, MCU, board),
  copies it into internal flash, keeps the previous image on NOR, counts
  unconfirmed boots, and rolls back. An install cut by a power loss
  resumes from the NOR state record at the next boot. The bootloader itself
  is updated only through ROM DFU. Today's CONFIRM/rollback contract
  ([ota.md](../../docs/protocol/ota.md)) holds. Its pure part (image
  checks, slot state machine) is a shared library with native tests, which
  the aux bootloader (aux Phase 10) also uses.
- **The app receives OTA** over the link and writes the staging slot, off
  real-time paths, refused while armed, as today.
- **The KV store is littlefs** on the NOR, behind `core_os::KvStore`, off
  real-time paths like NVS today.
- **Recovery is the ROM USB DFU.** The reboot-to-loader command (§6.7)
  enters it without the BOOT0 key, and the key is needed only when nothing
  else runs. `bench_fw.py` flashes through DFU with the STM32CubeProgrammer
  CLI, an external tool it finds through a setting (D-72).
- A board without external flash (internal-only staging) is a non-goal of
  this line (D-14, D-61).

## 9. The STM32H723 target

- **Board:** WeAct MiniSTM32H723 (STM32H723VGT6). USB-C goes to the MCU, and
  it has BOOT0, reset and user keys. The vendor lists an 8 MB SPI flash and
  an 8 MB OSPI flash, an LCD, a TF card slot and a camera port; M6 verifies
  all of it on the schematic. The board has no debugger (D-1, D-30).
- **RTOS:** FreeRTOS with a 10 ms tick like the S3 (D-44); loops run from
  `TaskTimer` on a hardware timer. Interrupt priorities respect
  `configMAX_SYSCALL_INTERRUPT_PRIORITY`. Tasks that use the FPU follow the
  port's rules.
- **Caches:** I- and D-cache on from the start. DMA buffers live in an
  MPU-marked non-cacheable region (never DTCM), placed by the linker script
  and a buffer attribute; drivers make no cache-maintenance calls (D-46).
- **Watchdog:** the IWDG, fed by a supervisor task only while every loop and
  the link task show heartbeats. A reset leaves a crash record naming the
  starved task (D-45).
- **Crash record:** kept in RAM across reset (no-init section; the region is
  chosen in M6), written by the fault handlers and the watchdog path, and
  reported over the link after boot (§6.8). Before USB works, an LED blink
  code reports the boot stage.
- **RAM plan** (made in M6/M7): task stacks, DMA buffers, the capture ring
  (no PSRAM, so a smaller ring in AXI SRAM) and the core's RAM estimate per
  target.
- **Backend order** (D-47): core bring-up with the link, KV, OTA and mock
  types (M7); then `pwm_dir`, `quadrature` and `servo_pwm` on the shared TIM
  drivers (M10); then `bus.i2c`, `imu.bno055`, `bus.spi` and `link.aux`
  (M11).
- **Debugging without a probe** (D-39): DFU recovery, the LED code and the
  crash record. If bring-up stalls, Raspberry Pi's `debugprobe` goes on a
  spare Pico-class board (never the HIL fixture) and is used with OpenOCD
  or pyOCD.

## 10. Toolchain, vendor sources, checks and CI

- **Toolchain.** One pinned Arm GNU Toolchain, shared with `aux-f411`
  (D-6): a `tools/setup_linux.sh` profile for WSL and CI, and a
  version-checked Windows install. This line will most likely land it
  first (M6), as the F411 is not on hand.
- **`vendor/`** (D-50). The needed files only, copied unmodified into
  `vendor/<name>/`: CMSIS core, the CMSIS H7 device headers, the H7 LL/HAL
  drivers, the FreeRTOS kernel, TinyUSB, littlefs and STM32_open_pin_data.
  `vendor/MANIFEST` records each upstream URL, tag, commit and licence. A
  tool re-fetches and verifies the files, `gen` checks the manifest, and
  each source gets a notices entry.
- **Checks** (D-51). In M1 the S3 checks become `fw-s3`, `fw-s3-hil-app`
  and `fw-s3-package`, and `fw-nolog` retires with the console (M5). M6 adds
  `fw-h723`, which builds the app and the bootloader with zero warnings; M9
  adds `fw-h723-package`. The `hwcaps` tests join `native` (or a check of
  their own, decided in M3), and the generators join `gen`. Each check gets
  its scoped inputs (for `--affected`), a `CI_JOBS` entry and a CI job.
- **CI.** The STM32 builds run in an Ubuntu container with the Arm profile.
  CI is the PR gate (D-63). A PR that adds or changes a check, a toolchain
  or CI is labelled `ci:full` (D-64) and runs a new check once locally on
  Windows.

## 11. Host tools, GUI, CLI and vdev

- **libdrivelink:** v13 identity, pin names from `hwcaps`, the platform-neutral
  OTA image check, the solver (M12).
- **CLI:** identity in `info`; `config plan` with `pin: auto` and
  `unit: auto` (M12).
- **GUI:** platform identity and pin names in v13; capability-filtered pin
  pickers and auto-assign in M13.
- **Agent:** USB discovery by DriveLink strings and board naming (D-52).
- **vdev `--board`** (D-54) reports any board's identity and runs the same
  checks, defaulting to the S3 devkit. Host tests and conformance run in CI
  against at least the S3 and the WeAct board.
- **Tools:** `bench_fw.py` and `package_fw.py` work per target (DFU and
  reboot-to-loader for the H723); `version.py`, `dev.py` tasks and
  `jtag.py` (decoding the crash record instead of console panics) follow
  the new layout.

## 12. Bench and HIL

- **Inventory:** `docs/bench.example.toml` lists several main boards, each
  with its kind, flash method, ports and declared unconnected pins.
- **Locks:** one per main board, so S3 and H723 runs can proceed in
  parallel; shared equipment (the aux devkit, the RP2350 fixture) has its
  own lock (D-53).
- **Flashing per kind:** esptool for the S3; reboot-to-loader plus DFU
  (STM32CubeProgrammer), or OTA, for the H723.
- **Conformance:** the descriptor-driven suite runs on the H723 unchanged in
  principle, since it reads the device.
- **Nightly:** drivelink-hil-ops runs both boards.
- **Standing pin approval** extends to the H723's declared unconnected pins
  under the same conditions, once its first TIM runs in M10 pass under
  per-run approval and its inventory entry is reviewed (D-55, D-74); before
  M10 nothing on the H723 drives pins. The wording goes into
  `docs/bench.md` and the root `CLAUDE.md`. M10's encoder loopback and
  M11's bus links to the S3 aux are wired harnesses: each run asks first.
- **Stack gate:** the A3 stack gate and the loop-affinity smoke read the
  structured data of §6.8 instead of COM4 (D-38).

## 13. Diagnostics without a console

Neither MCU keeps a text console (D-38). Automation reads stack marks, loop
placement and the crash record over the link (§6.8), and people see the
same through the CLI and GUI. M4c moves that data onto the link, and
`tools/jtag.py` starts decoding the crash record there. Then M5 drops the
S3's console text:
- the firmware rules on `ESP_LOGx`, `DIAG_*` text and the no-log build
  change;
- `fw-nolog` retires.

The S3's native USB (COM4 on the bench) keeps JTAG. The bench keeps
flashing through COM3's CH343 with DTR/RTS.

## 14. Safety

- Existing rules are unchanged and get STM32 implementations: outputs off
  until configured, DISARM on link loss, emergency stop, motor reversal,
  SAVE/FACTORY_RESET refused while armed, flash work off real-time paths.
- **New rule** (D-36): a USB detach, bus reset or suspend DISARMs at once.
- **Reworded rule** (D-67): a force register shared by outputs is changed
  only by an atomic read-modify-write (interrupts masked on a single-core
  MCU); where the driver can't guarantee that (the S3's MCPWM driver), each
  output keeps its own. `firmware/components/CLAUDE.md` changes in M10.
- **The standing pin approval** extends to the H723 after qualification in
  M10 (D-55, D-74).
- STM32 pins are high-Z after reset. The board's pin overlay marks the pins
  that are pulled or driven at reset (SWD, for example) as unsafe at reset,
  and the checker refuses outputs there.
- **Option bytes are never written without asking** (RDP, BOOT addresses,
  write protection). The bench has no probe, so a wrong value can lock the
  board out.
- Any other safety-rule change found in a phase is asked first.

## 15. Testing

- **Native:** the `hwcaps` checker on every board, the generators
  (`tools/` tests), the link layer, the bootloader's pure part, STM32
  pure helpers, the shared FreeRTOS `core_os` logic where it can be faked.
- **Host:** the solver (feasible, infeasible with explanation, minimal
  change, determinism), v13 codecs (round-trip, exact length, malformed),
  vdev `--board` for each board, conformance on vdev for the S3 and the
  WeAct board.
- **Bench and HIL:** bare-board suites on both boards; H723 bring-up,
  OTA (including an interrupted update), TIM types and buses on declared
  unconnected pins.

## 16. Later MCUs

The layering and `hwcaps` must already allow for these, though none is
planned (D-57):
- **STM32G474**: the same STM32 platform, its own IP versions (HRTIM,
  FDCAN).
- **RP2350 as a main controller**: a third platform (Pico SDK), PIO and PWM
  slices, two cores.
- **ESP32-P4 and other ESP32s**: the same IDF platform, other pooled counts.
- **Dual-core STM32H745/H755**: Cortex-M7 and M4. Loop placement across
  unlike cores (the `core` enum allows two) and a second image.

## 17. Non-goals

Decided in D-61. This line does not build:
- **a web flasher for the H723**: the guide's browser flasher stays
  S3-only, and the H723 is flashed by the host tools (DFU through
  reboot-to-loader, then OTA);
- **host links beyond USB CDC and UART**: no Ethernet, CAN or Wi-Fi host
  link;
- **boards without external flash**: the internal-only H723 layout (§8.3).

## 18. Phases

See [roadmap.md](roadmap.md): M0 (these plans) to M14, each with its scope,
gate and dependencies, and the workflow; progress in
[status.md](status.md).

## 19. Open points

- Whether the user guide documents the H723 before it ships in a release
  (not made a non-goal in D-61).
- The exact v13 encodings (GET_INFO fields, the error category values, the
  crash record and task-stats bodies, unit param ranges and numbering).
- Which pid.codes test PID, and the pid.codes application (D-75).
- The NOR partition sizes, and the bootloader state record format.
- The H723 RAM plan and the capture ring size.
- ~~Whether the `hwcaps` tests join `native` or get their own check.~~
  (M3a: they join `native`.)
- Where each target declares its registered-type set, which the describe
  table, `tools/descriptor_hash.py` and `gen/registry.hpp` (one hash
  constant today) follow (M4a).
- **Unverified facts** (checked against primary sources by the phase that
  first relies on them):
  - RM0468 Table 15: the H723VG flash sectors and addresses, one bank of
    8 × 128 KB, 256-bit flash words with ECC (web sources agree; the table
    itself was not read);
  - ~~the H723 RAM regions (DTCM, AXI SRAM, ITCM/AXI sharing, SRAM1–4,
    backup SRAM);~~ (M6: RAM bases verified against `stm32h723xx.h v1.10.8`,
    `SRAM4` clocked out of reset while D2 `SRAM1/2` requires `RCC_AHB2ENR`,
    MPU 4 GB background blocks unmapped space; `TCM_AXI_SHARED` option bytes
    read on hardware in M6.)
  - ~~the WeAct schematic: external flash parts and pins, the USB-C wiring,
    the LED, the keys, and the pins the LCD, TF card and camera use~~
    (checked in M3b against schematic V1.2, see
    [phase-m3b.md](phase-m3b.md));
  - ~~AN2606: the H72x ROM bootloader interfaces (USB DFU, USART, I2C, SPI,
    FDCAN), the system-memory address (`0x1FF09800`, Pattern 10, 16 KB RAM from
    `0x24000000`) for reboot-to-loader, and its pins~~ (confirmed on hardware
    in M6 via software DFU jump + USB1 enumeration + `-s 0x08000000`);
  - ~~the H723 pins pulled or driven at reset;~~ (M6: DS13313 / RM0468 / AN5419:
    `PA13`/`PA15`/`PB4` pull-up, `PA14` pull-down, `PB3` floating, `NRST` weak
    pull-up, `BOOT0` external pull-down on WeAct V1.2, all other GPIOs analog/High-Z.)
  - ~~the WeAct board's supply configuration (the H723's LDO setting) and
    whether it senses VBUS, which the detach rule (§7) relies on~~
    (M3b: LDO supply, 2.2 µF on VCAP1/VCAP2; VBUS reaches no MCU pin);
  - the ST-LINK VCP limits (UM2448 §14.2) matter only on a board with an
    ST-LINK, not the WeAct;
  - ~~the STM32_open_pin_data licence and coverage of the H723;~~ (M3a:
    BSD-3-Clause in `vendor/MANIFEST` and H723 notices; H723VG pin table in `hwcaps`.)
  - which `debugprobe` releases support RP2350 boards;
  - RM0468: OCxM is not preloaded on general-purpose timers, and CCPC stays
    off on advanced timers (D-67, M10); ~~a system reset stops a
    software-started IWDG (D-71, RM0468 §50, confirmed on hardware in M6);~~
  - whether disabling the board's USB device with `pnputil` makes the board
    see a suspend or bus reset (D-73, M7).
