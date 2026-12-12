# STM32H723 Target (`weact_mini_stm32h723`)

Bare-metal firmware target for the DriveLink STM32H723VG (WeAct MiniSTM32H723 V1.2).
Builds two images from [memory_map.json](memory_map.json):

- `drivelink_h723_loader` — minimal sector-0 bootloader (`0x08000000`, 128 KB).
- `drivelink_h723_app` — main FreeRTOS application (`0x08020000`, 896 KB).

## Flash & RAM Partition

Defined once in [memory_map.json](memory_map.json); CMake generates
`stm32h723_memory.ld` and `target/memory_map.hpp`, and `tools/bench_fw.py h723`
reads the same JSON.

| Region | Base | Size | Purpose |
|---|---|---|---|
| `FLASH_LOADER` | `0x08000000` | 128 KB | Sector 0 minimal loader (immutable after M9 except via ROM DFU) |
| `FLASH_APP` | `0x08020000` | 896 KB | Sectors 1–7 application (`SCB->VTOR = 0x08020000`) |
| `ITCM` | `0x00000000` | 64 KB | Unused in M6; 32 B null guard at `0x00000000` |
| `DTCM` | `0x20000000` | 128 KB | Main stack at bottom growing toward `0x20000000` (overflow faults rather than corrupting `.data`/`.bss`), then `.data`/`.bss` |
| `AXISRAM` | `0x24000000` | 320 KB | `.axisram_bss` including FreeRTOS `ucHeap` (32 KB), zeroed before `__libc_init_array` |
| `D2_DMA` | `0x30000000` | 32 KB | D2 SRAM1+2 (`DRIVELINK_DMA_DATA` / `DRIVELINK_DMA_BUFFER`, Non-Cacheable, initialized before `__libc_init_array`) |
| `SRAM4_RET` | `0x38000000` | 4 KB | `.sram4_handoff` (versioned `HandoffBlock` + ECC flush word) followed by `.sram4_retained` |
| `SRAM4_BDMA` | `0x38001000` | 12 KB | Reserved for D3 BDMA buffers (M11) |

## MPU Map (Cortex-M7)

Configured from `target_stm32h723::initMpuAndCaches()` in [mpu_config.cpp](src/mpu_config.cpp)
via `stm32_cm7::initMpuAndCaches()` ([mpu_cache.cpp](../../platforms/stm32/cortex_m7/src/mpu_cache.cpp)),
which first disables and clears all 16 hardware MPU regions (`MPU->TYPE.DREGION`):

| Region | Address | Size | Permissions / XN | Attributes | Notes |
|---|---|---|---|---|---|
| 0 | `0x00000000` | 4 GB | No access, XN | Strongly Ordered | Background deny; blocks speculative reads to uninitialized OCTOSPI (`0x90000000`) and stops DTCM stack overflow below `0x20000000` |
| 1 | `0x08000000` | 1 MB | RO, exec | Normal WBWA | Internal Flash |
| 2 | `0x20000000` | 128 KB | RW, XN | Normal Non-Cacheable | DTCM (CPU-only `.data`/`.bss` and main stack) |
| 3 | `0x24000000` | 320 KB (`512 KB`, `SRD=0xE0`) | RW, XN | Normal WBWA | AXI SRAM (`ucHeap`) |
| 4 | `0x30000000` | 32 KB | RW, XN | Normal Non-Cacheable (`TEX=1,C=0,B=0,S=0`) | D2 SRAM1+2 DMA buffers |
| 5 | `0x38000000` | 16 KB | RW, XN | Normal Non-Cacheable | Full SRAM4 (4 KB handoff/retained + 12 KB BDMA) |
| 6 | `0x40000000` | 512 MB | RW, XN | Shareable Device | Peripheral registers |
| 15 | `0x00000000` | 32 B | No access, XN | Strongly Ordered | Null-pointer dereference guard in highest region (cannot be overridden by lower regions) |

> [!NOTE]
> `UID_BASE` (`0x1FF1E800`, STM32 96-bit unique device ID) is blocked by Region 0 in M6. M7 must add a Read-Only MPU region for the system memory / UID range before reading device identity.
> Note on stack overflow: crossing below `0x20000000` on exception entry fails stacking and locks up the core until `IWDG1` resets it (no crash record is written).

## Clock Tree (`480 MHz`, VOS0, LDO)

Defined in [target_config.hpp](config/target_config.hpp) as `constexpr` `kClockPlan` and verified at compile time and by native tests (`test_stm32_boot`):

- **Supply / VOS:** Internal LDO (`PWR_CR3` written only by the app; loader never touches it), VOS0 (no `CPU_FREQ_BOOST`).
- **HSE:** `25 MHz` (from board config), `PLL1`: `M=5` (5 MHz ref, `Range4To8MHz`), `N=96` (480 MHz VCO, `Wide192To836MHz`), `P=1` (`480 MHz` SYSCLK/CPU), `Q=10` (`48 MHz` USB).
- **Bus dividers:** `D1CPRE=/1` (480 MHz CPU), `HPRE=/2` (240 MHz AXI/AHB & timers), `D1PPRE/D2PPRE1/D2PPRE2/D3PPRE=/2` (120 MHz APB1–4).
- **Flash:** `3` wait states (`FLASH_LATENCY_3`) and `WRHIGHFREQ = 3`.
- **Kernel note (M7/M9/M11):** `PLL1Q` (`48 MHz`) is also the default kernel clock for `SPI1/2/3` and `SDMMC1`, capping the board's `SPI1` NOR at `24 MHz`. Later phases may move USB or SPI1 to `PLL3` by changing `kClockPlan` alone.

## LED (`PE3`) & Key (`PC13`)

`PE3` (active-high user LED) encodes status via `stm32_boot::LedCode`:

| Blinks | Meaning |
|---|---|
| 1 blink / 1 s (`120 ms` on) | Healthy heartbeat |
| 2 blinks | `LoaderNoValidApp` (no valid app in Sector 1) |
| 3 blinks | `ClockInitFail` |
| 4 blinks | `CrashHardFault` |
| 5 blinks | `CrashMemManage` |
| 6 blinks | `CrashBusFault` |
| 7 blinks | `CrashUsageFault` (triggered by K1 short press `50..1500 ms` -> `UDF #0`; shown once and cleared until next `NRST`) |
| 8 blinks | `CrashWatchdog` (`RCC_RSR_IWDG1RSTF`) |
| 9 blinks | `CrashOther` (`Assert`) |
| Fast 10 Hz (`50 ms` on/off) | `DfuArming` (K1 held `1.5–2.0 s`; hold `>= 2.0 s` requests ROM DFU + resets) |

## Build & Bench Flash

```powershell
# Validation build (configure + zero-warning Ninja build for loader & app)
python tools/validate.py --only fw-h723

# Build and flash over USB ROM DFU (WeAct BOOT0 held while resetting or after K1 >= 2 s hold)
python tools/bench_fw.py h723 --start
```
