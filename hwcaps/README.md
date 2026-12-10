# `hwcaps` — Hardware Capabilities & Resource Checker

Pure C++20 static library (`drivelink::hwcaps`, CMake package `drivelink_hwcaps`)
shared by firmware, the host (`libdrivelink` solver), `vdev`, and aux targets.

## Constraints

- **Pure C++20** (`-std=c++20` without GNU extensions, `-Wall -Wextra -Werror`).
- No ESP-IDF, FreeRTOS, HAL, or OS headers.
- No exceptions, no RTTI, and **zero heap allocations** in lookup and checker paths.
- Never hand-edit generated files under `hwcaps/include/drivelink/hwcaps/gen/`
  or `hwcaps/mcus/`.

## Contents

- `defs/registry.yaml`: permanent `McuKind`, `BoardId`, and `LinkTransport` enums.
- `defs/mcus/*.yaml`: MCU definitions (`esp32s3` manual; `stm32h723vgtx` and
  `stm32f411ceux` parsed from `vendor/stm32_open_pin_data/`).
- `include/drivelink/hwcaps/`:
  - `types.hpp`: `stm32Pin()`, `pin_flag`, `PinFunction`, `PeripheralKind`, `PinAltFunc`, `PinDesc`, `PeripheralPool`.
  - `mcu.hpp`: `Mcu` descriptor and lookup helpers (`findPin`, `findPool`, `findAltFunc`, `pinSupportsFunction`).
  - `board.hpp`: `Board`, `PinOverlay`, overlay helpers (`pinFlags`, `pinLabel`, `isModulePinAllowed`, `isLinkPinAllowed`).
  - `checker.hpp`: bounded stack-only `checkInstance()`, `checkLayout()`, `isValidUartLink()`.
  - `registry.hpp`: generated registry enums and MCU table exports.

## Pin encoding (`uint8_t`)

- **STM32**: `(port - 'A') << 4 | pin` (`PA0 = 0x00`, `PK15 = 0xAF`; `stm32Pin('A', 8)`).
- **ESP32-S3**: GPIO number (`0..48`, excluding `22..25`).
- **`kNoPin = 0xFF`**: optional or unset pin (skipped by checker).

## Checker rules

- Checks pin existence, `kReserved` / `extra_reserved_pins` / `kLinkOnly` (blocked for modules, allowed when `check_link_pins` is true), `kInputOnly` on outputs, `kUnsafeAtReset` on outputs, and pin uniqueness within and across valid instances.
- **Pooled MCUs (`gpio_matrix == true`, ESP32-S3):** validates unit bounds against `PeripheralPool`, tracks exclusive units and pool capacity, and enforces shared `sub_unit` frequencies (e.g. LEDC timers sharing a frequency across channels).
- **Fixed-AF MCUs (`gpio_matrix == false`, STM32):** resolves `(peripheral, unit, channel, alt_func)` from `PinDesc::alt_funcs`, enforces group coherence (e.g. encoder A/B on distinct CH1/CH2 of one encoder-capable timer, I2C SDA/SCL on one I2C peripheral), exclusive ownership for encoders/buses, and shared `Timer` PWM channels at a single frequency (`FrequencyConflict` on mismatch, `ChannelConflict` on duplicate channel).
- Failed instances in `checkLayout()` do not reserve pins or units against later instances.

## Generators

```bash
python tools/hwcaps/gen.py            # regenerate registry and MCU tables
python tools/hwcaps/gen.py --check    # verify generated files are current (runs in `gen`)
```
