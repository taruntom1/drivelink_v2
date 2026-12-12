# `hwcaps` — Hardware Capabilities & Resource Checker

Pure C++20 static library (`drivelink::hwcaps`, CMake package `drivelink_hwcaps`)
shared by firmware, the host (`libdrivelink` solver), `vdev`, and aux targets.

## Constraints

- **Pure C++20** (`-std=c++20` without GNU extensions, `-Wall -Wextra -Werror`).
- No ESP-IDF, FreeRTOS, HAL, or OS headers.
- No exceptions, no RTTI, and **zero heap allocations** in lookup and checker paths.
- Never hand-edit generated files under `hwcaps/include/drivelink/hwcaps/gen/`,
  `hwcaps/mcus/`, `hwcaps/boards/` or `docs/boards/`.

## Contents

- `defs/registry.yaml`: permanent `McuKind`, `BoardId`, and `LinkTransport` enums.
- `defs/mcus/*.yaml`: MCU definitions (`esp32s3` manual; `stm32h723vgtx` and
  `stm32f411ceux` parsed from `vendor/stm32_open_pin_data/`).
- `defs/boards/*.yaml`: one board per registry `BoardId` (part, pin overlay with
  flags and labels, host link, LED, external flash). The generator emits
  `boards/board_*.cpp`, `gen/boards.hpp` (`kAllBoards`, `findBoard()`) and the
  pin tables in [`docs/boards/`](../docs/boards/README.md). A board's `hash` is
  a CRC-32 over the registry, its MCU table and the board. The loader refuses
  a key repeated in one mapping (a pin listed twice), and a `spi_slave` or
  `i2c_slave` link needs exactly its 4 or 2 pins marked `link_only`.
- `include/drivelink/hwcaps/`:
  - `types.hpp`: `stm32Pin()`, `pin_flag`, `PinFunction`, `PeripheralKind`, `PinAltFunc`, `PinDesc`, `PeripheralPool`.
  - `mcu.hpp`: `Mcu` descriptor and lookup helpers (`findPin`, `findPool`, `findAltFunc`, `pinSupportsFunction`).
  - `board.hpp`: `Board`, `PinOverlay`, `ExternalFlash`, overlay helpers (`pinFlags`, `pinLabel`, `isModulePinAllowed`, `isLinkPinAllowed`).
  - `checker.hpp`: the incremental `LayoutChecker` (D-88), and the bounded stack-only `checkInstance()`, `checkLayout()` and `isValidUartLink()`.
  - `claims.hpp`: `claimsFor()`, which turns a type's pin needs and its param values into `PinClaimRequest`s.
  - `pin_set.hpp`: `PinSet`, a fixed 256-bit set of pin codes.
  - `registry.hpp`: generated registry enums, MCU and board table exports.

## Pin encoding (`uint8_t`)

- **STM32**: `(port - 'A') << 4 | pin` (`PA0 = 0x00`, `PK15 = 0xAF`; `stm32Pin('A', 8)`).
- **ESP32-S3**: GPIO number (`0..48`, excluding `22..25`).
- **`kNoPin = 0xFF`**: optional or unset pin (skipped by checker).

## Checker rules

- Checks pin existence, `kReserved` / `extra_reserved_pins` (a `PinSet`) / `kLinkOnly` (blocked for modules, allowed when `check_link_pins` is true), `kInputOnly` on outputs, `kUnsafeAtReset` on outputs, and pin uniqueness within and across valid instances.
- **Pooled MCUs (`gpio_matrix == true`, ESP32-S3):** validates unit bounds against `PeripheralPool`, tracks exclusive units, per-unit SPI chip-select limits (`unit_cs_limits`, `CsLimit` for `PinFunction::SpiCs`), and pool capacity, and enforces shared `sub_unit` frequencies (e.g. LEDC timers sharing a frequency across channels).
- **Fixed-AF MCUs (`gpio_matrix == false`, STM32):** resolves `(peripheral, unit, channel, alt_func)` from `PinDesc::alt_funcs`, enforces group coherence (e.g. encoder A/B on distinct CH1/CH2 of one encoder-capable timer, I2C SDA/SCL on one I2C peripheral; `PinFunction::SpiCs` uses any output GPIO in the SPI group), exclusive ownership for encoders/buses, and shared `Timer` PWM channels at a single frequency (`FrequencyConflict` on mismatch, `ChannelConflict` on duplicate channel).
- Failed instances in `checkLayout()` do not reserve pins or units against later instances.
- **Units (D-87):** with `require_explicit_units`, a peripheral claim without its unit, or an LEDC claim without its timer (`sub_unit`), is `UnitRequired`; without it the checker picks free units (`PoolExhausted` when none is left). A sub-unit is `InvalidUnit` on a peripheral without frequency units (MCPWM, PCNT, every STM32 peripheral). A layout that would hold more than `kMaxUnitClaims` units or `kMaxFreqClaims` frequency units is `TooManyClaims`.
- **`LayoutChecker` (D-88):** `reset(board, opts)`, then `check(instance)` per instance and `commit()` for the ones the caller keeps; a check that is not committed reserves nothing. It holds about 2.3 KB (the committed state and one instance's delta), so the device keeps one in setup-time storage instead of on a task stack. `checkLayout()` runs one on the stack.
- **Claims from needs:** `claimsFor(needs, frequency_param_id, value, out)` takes any needs table shaped like `protocol::defs::PinNeed` (D-96): the pin, unit and sub-unit come from the named params (`kNoParamId` for none), and the frequency param sets `frequency_hz` on PWM claims.

## Generators

```bash
python tools/hwcaps/gen.py            # regenerate registry, MCU and board tables and docs/boards/
python tools/hwcaps/gen.py --check    # verify generated files are current (runs in `gen`)
```

A module type's pin needs (the function of each `gpio` param, its group,
its unit and sub-unit params and its frequency param) live in the type
descriptor, `protocol::defs::TypeDesc::pin_needs`, generated from
`protocol/defs/` by `tools/gen/gen.py` (D-96). hwcaps has no protocol
dependency: callers turn needs into `PinClaimRequest`s.
`protocol::defs::PinFunction` mirrors `PinFunction` here, checked by
`protocol/test/test_pin_needs.cpp`.

## Consumers and packaging

- Firmware core: `CoreConfig::board` (the S3 devkit on the ESP32-S3 target)
  decides which pins a layout and the serial link may use
  (`isModulePinAllowed`, `isLinkPinAllowed`); the BNO055 bus checks its port
  and pins on it. IDF builds it as the `hwcaps` component
  (`EXTRA_COMPONENT_DIRS`); native builds add it through
  `firmware/components/native.cmake` unless the caller already did.
- `libdrivelink` links it PUBLIC (`find_dependency(drivelink_hwcaps)` in its
  package config); the host superbuild adds it beside `protocol/`.
- `aux_controller/test/native` builds it with `-Werror -pedantic-errors` and
  checks the aux devkit board files against the generated aux boards.
- ROS: the `drivelink_hwcaps` package ([package.xml](package.xml)), built
  before `drivelink` by `tools/ros_check.sh` and `tools/package_ros.py`.
- The STM32 tables derive from STM32_open_pin_data (BSD-3-Clause), listed in
  the firmware, host and GUI third-party notices.
