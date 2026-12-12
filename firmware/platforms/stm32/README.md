# STM32 Platform (`firmware/platforms/stm32/`)

Shared bare-metal and FreeRTOS platform layer for DriveLink STM32 targets
(`stm32h723` main controller and later `aux-f411`, D-6).

## Layout

| Path | Purpose | Build |
|---|---|---|
| `cmake/arm-none-eabi.cmake` | Cross-compilation toolchain file (Arm GCC, `--specs=nano.specs`) | Arm targets |
| [`core_os/`](core_os/README.md) | FreeRTOS task hook, internal heap and TIM6 monotonic clock | H723 application |
| `boot/` | Pure C++20 boot contract: versioned SRAM4 `HandoffBlock`, app vector checks, `LedCode` patterns, checked `H723ClockPlan` | `native` & Arm targets |
| `cortex_m7/` | Cortex-M7 bare-metal helpers: table-driven 16-region MPU & I/D-cache setup, D2/AXI/SRAM4 section macros & ECC flush, fault trampolines, vector-table jump | Arm Cortex-M7 targets |

## Constraints

- `boot/` is pure C++20 with zero CMSIS, LL/HAL, FreeRTOS, or OS headers, and is unit-tested in `firmware/test/native/`.
- All first-party targets compile with `-Wall -Wextra -Werror`.
- Third-party `vendor/` includes are added as `SYSTEM` headers and never patched.
- Never name any file or directory `aux` (Windows reserves the name).
