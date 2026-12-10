# Multi-controller support — Findings

Facts gathered on 2026-12-10 for the session that plans main-controller
support for more MCUs, starting with the STM32H723. This file holds no plan.
Paths are from `main` after the `aux_controller` promote. Re-check them
before relying on them.

## Decisions already taken by the user

- **One trunk.** `aux_controller` (aux Phases 0–8) and `hil_automation`
  (HIL A1–B1) were promoted into `main` on 2026-12-10
  ([#221](https://github.com/drivelinkorg/drivelink_v2/pull/221)). Multi-controller work
  starts from `main` on the `multi_controller` branch.
- **H723 firmware stack.** FreeRTOS with ST LL/HAL, built with CMake and
  arm-none-eabi. This is the same pattern the F411 aux target is designed
  for. The ESP32-S3 stays on ESP-IDF.
- **Hardware.** An STM32H723 board is on hand. It was meant to be the aux
  Phase 12 HIL fixture, but the RP2350 now does all HIL fixture work, so the
  H723 is free to be a main controller. The exact board was not recorded.

## Work paused on hardware

- Aux Phases 9–12 wait for the STM32F411 (`plans/aux_controller/status.md`).
  Phase 9 adds `aux_controller/targets/stm32f411/`, the `aux-f411` check, a
  pinned Arm GNU Toolchain and ST LL/CMSIS under `vendor/`. Multi-controller
  work and Phase 9 would share the toolchain and `vendor/` setup, and
  whichever lands first adds it.
- HIL C1–E wait for the RP2350 (`plans/hil_automation/status.md`).
- Both lines now branch from `main` and open their PRs into `main`.

## Main firmware today

The main firmware is an ESP-IDF 5.5.2 project in `firmware/`. Components are
in `firmware/components/`, and `firmware/main/main.cpp` assembles them in
`app_main`.

**Already portable.** About 74% of first-party firmware lines contain no IDF
code. Those sources already build on a second platform:

- the native doctest suite, `firmware/test/native/CMakeLists.txt`, which has
  only two shims (`esp_log.h`, `sdkconfig.h`) and fake hardware;
- the virtual device, `host/vdev/CMakeLists.txt`.

These parts are pure:

- `pid`, `cascade`, `velocity_estimator` and `mod_mock`;
- `core`, except `src/idf/`;
- module logic, except each module's `src/idf/`;
- the `diag` protocol and table;
- `protocol/`.

**Backends are chosen by which sources CMake lists, never by `#ifdef`**
(`firmware/components/CLAUDE.md`).

**Existing seams**, each with an `idf/` backend and a native fake or
simulation:

- `core_os` is the OS layer: tasks, timers, events, mutex, clock, KV store,
  OTA, boot info, memory and atomics. Its backends are in
  `core_os/backend/idf` and `core_os/backend/native`.
- `mod_motor/include/mod_motor/hardware.hpp` (`PwmDirOutput`,
  `QuadratureCounter`), with `src/idf/motor_hw_idf.cpp` built on
  `motor_hal` (MCPWM) and `rotary_encoder_hal` (PCNT).
- `mod_servo/include/mod_servo/hardware.hpp`, built on `servo_hal` (LEDC).
- `mod_imu_bno055/include/mod_imu_bno055/bus.hpp`, built on IDF
  `i2c_master`.
- `mod_aux_link/include/mod_aux_link/reset_line.hpp`, built on IDF GPIO.

**Missing seams:**

- **Host transport.** `core/src/idf/core_link.cpp` calls
  `uart_comm::UartComm` and FreeRTOS queues directly. It also reads the
  device id from the eFuse MAC and the build id from `esp_app_desc`.
- **SPI and I2C master.** `bus.spi` and `bus.i2c` are whole IDF classes
  (`mod_bus/src/idf/hardware_bus.hpp`, `bus_spi.cpp`, which hard-codes
  `SPI2_HOST` and `SPI3_HOST`). Only the budget and timing math is pure
  (`mod_bus/priv_include/hardware_bus_logic.hpp`).

**ESP32-S3 facts that leak out of the backends:**

- `core/include/core/gpio_policy.hpp` holds the `kEsp32s3*` pin masks
  (GPIO 0–48, reserved 19/20 and 26–37, UART0 on 43/44). `core_config.hpp`
  uses them as defaults, and `core/src/link_settings.cpp` (lines 81 and 182)
  checks `kEsp32s3Allowed` directly.
- `core_os::Err` (`core_os/include/core_os/types.hpp`) carries `esp_err_t`
  values on IDF. Some callers compare it with `ESP_OK`, for example
  `motor_hw_idf.cpp`.
- `diag/include/diag.hpp` includes `esp_err.h`, `esp_log.h` and
  `sdkconfig.h`.
- The public headers of `rtos_util` and `uart_comm` use `esp_timer`,
  `esp_err_t` and `sdkconfig.h`.
- Pool sizes are fixed in the pool headers: `pcnt_pool.hpp` has
  `kMaxUnits = 4`, `ledc_pool.hpp` has 8 channels and 4 timers, and
  `mcpwm_pool.hpp` has 6 operators.
- `mod_imu_bno055/bus.hpp` limits pins to 48 and the I2C port to 0 or 1.
- `firmware/sdkconfig.defaults` sets the S3 target, octal PSRAM, 16 MB flash,
  rollback and the USB-Serial-JTAG console. `firmware/partitions.csv` has
  two 4 MiB OTA slots.
- `core/src/idf/core_config_idf.cpp` maps Kconfig into `CoreConfig`.

## Wire protocol and host

The protocol is version v12 and the repo is at `VERSION` 0.3.2. There is no
wire backward compatibility: a wire change bumps the version and updates
firmware, host and `docs/protocol/` together (root `CLAUDE.md`).

**Host link.** UART 8N1 at 921600 baud by default, usually through a CH343
USB adapter. Frames are `AA AA AA | type | len | hcrc | payload | crc16`
(`docs/protocol/framing.md`). The default link pins 43/44 appear in
`protocol/defs/system.yaml` and `host/libdrivelink/include/drivelink/link.hpp`.

**Self-description gaps:**

- GET_INFO (`docs/protocol/core.md`) reports versions, build id, descriptor
  hash, capacities, loops, a 6-byte device id (the MAC) and the name. It has
  no MCU or board identity, no pin capability table and no peripheral
  counts.
- The describe family serves the whole generated catalogue
  (`core/src/command_service.cpp` walks `defs::kTypeTable`), not the types a
  device registered. The descriptor hash
  (`tools/gen/descriptor_hash.py`) is the same for every build.
- A pin is a `u8` param with the `Gpio` flag, and `0xFF` means none. Valid
  pins are enforced only on the device, through a `uint64_t` mask
  (`core/src/layout_validation.cpp`). An STM32 encoding of `port << 4 | pin`
  goes past 63. The GUI shows pins as "GPIO n".
- `protocol/defs/loop.yaml` gives loop placement as the dual-core enum
  `core_0`, `core_1`, `any`. The H723 has one core.
- Some defs descriptions state S3 counts ("MCPWM… at most 6", "PCNT… at most
  4").

**OTA is tied to the ESP image format:**

- `protocol/include/drivelink/protocol/ota_image.hpp` parses the ESP app
  image (magic `0xE9`, chip id, `esp_app_desc`, ELF SHA) and fixes
  `kOtaSlotBytes` at 4 MiB.
- `host/libdrivelink/src/ota.cpp` expects "a complete unsigned ESP32-S3
  application .bin".
- `docs/protocol/ota.md` defines the running hash as `app_elf_sha256` and the
  OTA error field as an `esp_err_t`.

**Host tools that assume the ESP32:**

- `host/agent/src/ports.cpp` recognises only VID:PID `303a:1001` (S3 native
  USB) and `1a86:55d3` (CH343), and names devices `esp-*`.
- `tools/package_fw.py` uses `esptool merge_bin` and the Xtensa
  `addr2line`.
- `tools/bench_fw.py` uses `idf.py` and esptool, checks for `ESP32-S3`, and
  reads `partitions.csv`.
- `tools/validate.py`, `tools/dev.py`, `tools/jtag.py` and
  `tools/version.py` also reference IDF or esptool.

## Patterns already in the repo worth reusing

- The **aux link HELLO** already describes an MCU
  (`protocol/include/drivelink/protocol/aux_link/session.hpp`):
  - `McuKind { Esp32s3 = 1, Stm32f411 = 2 }` and a unique id;
  - a `PinEntry` table: the code (STM32 `port << 4 | pin` or the ESP GPIO
    number), flags such as `kUnsafeAtReset`, and up to four `Capability`
    entries;
  - `PeripheralKind`, in `aux_link/channels.hpp`: Gpio, Timer, Mcpwm, Pcnt,
    Ledc.
- **Aux board model** (`aux_controller/common/include/drivelink/aux_common/board.hpp`):
  - `Board` has the transport, pin table, peripheral pools, limits and
    straps;
  - `checkBoard()` checks a board, and `checkConfigure()` dry-runs a
    configuration against it;
  - capabilities are either pooled ("any unit", for the ESP pin matrix) or a
    fixed unit and channel (STM32 timers, which share a frequency per
    timer).
- The **aux HAL** is one virtual interface,
  `aux_controller/common/include/drivelink/aux_common/hal.hpp`, for motor,
  encoder, servo, driver enable and straps.
- **One CMake file, two builds.** `aux_controller/common/CMakeLists.txt`
  registers an IDF component under `ESP_PLATFORM` and a plain static library
  otherwise. The IDF build, native tests and vdev use the same file.
- The **aux S3 target** (`aux_controller/targets/esp32s3/`) shows how a
  target is laid out:
  - pure board files and helpers, tested natively;
  - SDK code in `main/`;
  - the board chosen by a Kconfig choice and sdkconfig fragments.
- The aux design has more on the STM32 side (`plans/aux_controller/design.md`):
  - §7 covers the target layout and STM32 pin tables.
  - §8 covers an own bootloader with the ROM bootloader as recovery.
  - It also names the STM32G474 as a possible later aux target.

## Build and CI

- `tools/validate.py` has one `CHECKS` list. The firmware checks are `fw`,
  `fw-nolog`, `fw-hil-app`, `fw-package`, `native`, `aux-native` and
  `aux-s3`.
- `CI_JOBS` maps checks to `.github/workflows/ci.yml` jobs.
  `tools/tests/test_validate.py` (`CiJobsTest`) fails when the two disagree.
- A new target slots in as:
  - a new `Check` with its inputs and a toolchain probe;
  - a `CI_JOBS` entry;
  - a CI job.
- On a PR, CI runs only the jobs whose inputs the PR touches (`--affected`).
  `ci:full` adds arm64.
- `plans/aux_controller/implementation.md` (Validation and CI, Phase 9) has
  the toolchain and `vendor/` recipe for `aux-f411`:
  - a `tools/setup_linux.sh` profile;
  - a version-checked Windows install;
  - pinned, untouched vendor sources with a notices entry.

## Bench and HIL

- The bench has one ESP32-S3 main board (`1cdbd446ff38`, COM3, native USB
  COM4) and a second S3 devkit used as an aux (COM5). Their state is in
  `plans/hardware-checklist.md#board-state`. Runs are logged in
  `plans/hardware-log.md`.
- The HIL runner is `tools/hil.py`, with the bench library in
  `host/test/bench/` and the pytest harness in `host/test/hil/`. Flashing goes
  through `tools/bench_fw.py`, which is esptool-only. The bench inventory
  (`docs/bench.example.toml`) describes one main board.
- HIL conformance (`host/test/hil/test_conformance.py`) is driven by the
  descriptor and runs on `vdev` or `bench`.
- Standing pin approval covers only the A3 runner on GPIOs declared
  unconnected (root `CLAUDE.md`, `docs/bench.md`). Driving any other output
  pin needs the user's approval.
- The private control repo
  ([drivelink-hil-ops](https://github.com/drivelinkorg/drivelink-hil-ops))
  runs the nightly HIL with `hil.yml`. It resolves `main` since
  drivelink-hil-ops#1.
