# M6 — Arm Toolchain, `vendor/`, STM32H723 Skeleton, Minimal Loader, and `fw-h723`

Next: Step 7 — Validation checks, WeAct MiniSTM32H723 bench verification, and PR.

M6 brings up the bare-metal Arm GNU Toolchain (`14.3.rel1`), the M6 `vendor/` sources, the shared STM32 platform skeleton (`firmware/platforms/stm32/`), the minimal sector-0 loader, the minimal STM32H723 application (`firmware/targets/stm32h723/`), DFU flashing in `tools/bench_fw.py`, `docs/adding-a-target.md`, and the `fw-h723` validation check and CI job (`image-arm`). Branch `multi_controller-phase-m6` from `origin/main` (`f104ef3`); PR into `main` labelled `ci:full`.

Estimate: ~3,400–3,800 changed hand-written lines (code, CMake, linker templates, tooling, tests, docs; `vendor/` and generated notices not counted), so no split. Re-rated: difficulty 8, importance 9.

## Agreed decisions (D-85)

1. **Pinned Arm GNU Toolchain (`14.3.rel1`, GCC `14.3.1`):** Installed from `armkeil.blob.core.windows.net` with verified SHA-256 checksums in `tools/setup_linux.sh arm` (`x86_64` and `aarch64`, `/opt/arm-gnu-toolchain-14.3.rel1`) and `tools/setup_windows.py arm` (`%LOCALAPPDATA%\drivelink\tools\arm-gnu-toolchain-14.3.rel1\`, run by the user from their terminal). CI builds `image-arm` (`amd64` only, Proposal 18).
2. **Proposals 15–18 confirmed:**
   - **P15:** Defer TinyUSB and littlefs vendoring to M7 (M6 compiles neither); M6 and M7 scopes updated in `roadmap.md`.
   - **P16:** ST LL drivers only in M6 (`stm32h7xx.h`, `stm32h723xx.h`, `system_stm32h7xx.h`, and only the LL headers/sources M6 includes); no `stm32h7xx_hal_conf.h` or HAL `.c` files.
   - **P17:** Run FreeRTOS in M6 (`portable/GCC/ARM_CM4F` per `ARM_CM7/ReadMe.txt` for CM7 `r1p2`, 100 Hz / 10 ms tick, `heap_4.c` with `configAPPLICATION_ALLOCATED_HEAP=1` in AXI SRAM) for the app heartbeat and K1 task.
   - **P18:** `image-arm` is `amd64`-only in CI; the app starts software IWDG (~4 s timeout) and refreshes it in its task loop so bench step 4 proves on hardware that a system reset stops a software-started IWDG (D-71).
3. **Checked 480 MHz VOS0 clock plan (no `CPU_FREQ_BOOST`, option bytes untouched per D-77):**
   - 480 MHz chosen over 520 MHz because 520 MHz cannot be integer-divided from PLL1Q to an exact 48 MHz USB clock.
   - Internal LDO (`PWR_CR3` written only by the app, never the loader; read-back accepts LDO if ROM already set it), VOS0, HSE = 25 MHz (from board-keyed target config, not hardcoded in `clocks.cpp`), PLL1 `M=5`, `N=96`, `P=1` (480 MHz SYSCLK), `Q=10` (48 MHz USB), `R`/PLL2/PLL3 off, wide VCO (480 MHz ≤ 836 MHz), `4–8 MHz` input range, integer mode, `D1CPRE=/1`, `HPRE=/2` (240 MHz AXI/AHB & TIM kernel clocks), `D1PPRE/D2PPRE1/D2PPRE2/D3PPRE=/2` (120 MHz APB1–4).
   - `FLASH_LATENCY_3` and `WRHIGHFREQ = 0b11` derived from a `constexpr` RM0468 table lookup in `ClockPlan`, checked by `static_assert`s and native tests.
   - `initClocks()` switches to HSI and disables PLLs first (never assumes fresh reset, e.g. `-s 0x08000000` after DFU), sets dividers before switching SYSCLK to 480 MHz, uses bounded timeouts (clock failure reports via LED), and exports runtime RCC kernel-clock query helpers (`configCPU_CLOCK_HZ = SystemCoreClock`).
4. **Single-source flash & RAM layout (`firmware/targets/stm32h723/memory_map.json`):**
   - Generates linker memory script and `target/memory_map.hpp` (`isValidAppVectorTable()` ranges, handoff address); `tools/bench_fw.py` reads the same JSON.
   - Flash (1 MB, 8 × 128 KB): Sector 0 loader (`0x08000000`, 128 KB), Sectors 1–7 app (`0x08020000`, 896 KB).
   - RAM: DTCM (`0x20000000`, 128 KB — main stack at bottom growing toward `0x20000000`, CPU-only `.data`/`.bss`), AXI SRAM (`0x24000000`, 320 KB — bulk & FreeRTOS `ucHeap`), D2 SRAM1+2 (`0x30000000`, 32 KB — clocks enabled in `SystemInit`, Non-Cacheable DMA), D3 SRAM4 (`0x38000000`, 16 KB — Non-Cacheable; first 4 KB versioned `NOLOAD` loader–app handoff, remaining 12 KB reserved for BDMA in M11), ITCM (`0x00000000`, 64 KB — unused in M6, guarded at `0x00000000` by 32 B no-access MPU region).
   - Full 8-region MPU map: Region 0 4 GB no-access/XN background (blocks speculative reads into `0x90000000` OCTOSPI and catches DTCM stack underflow), Flash RO/exec WBWA, DTCM RW/XN, AXI SRAM 320 KB (`SRD = 0xE0`) RW/XN WBWA, D2 SRAM1+2 RW/XN Non-Cacheable, SRAM4 16 KB RW/XN Non-Cacheable, Peripherals RW/XN Device, `0x00000000` 32 B null guard.
5. **Loader POR/BOR ECC guard, reset flags, faults & DFU:**
   - Loader `Reset_Handler` runs `loaderEarlyCheck()` before `.data`/`.bss`/`SystemInit`: checks `RCC->RSR` for `PORRSTF`/`BORRSTF` before reading SRAM4 (writes whole-word empty handoff on POR/BOR), otherwise checks DFU magic, clears magic + copies `RSR` into versioned handoff + clears `RSR` via `RMVF` + flushes SRAM4 ECC, and jumps to ROM DFU before caches, MPU, `PWR_CR3`, or IWDG start.
   - App enables `MemManage`, `BusFault`, and `UsageFault` in `SHCSR`; trampolines pick MSP/PSP from `EXC_RETURN` bit 2; each fault handler has a distinct `PE3` LED blink code; K1 short press executes `UDF #0` (`UsageFault_Handler`), consumed once on boot and cleared after latching.
   - `tools/bench_fw.py h723` locates `STM32_Programmer_CLI` via `--programmer` / `DRIVELINK_STM32_PROGRAMMER_CLI` / `PATH`, takes a separate `bench-h723.lock`, and supports `-s` (`--start`) and `--no-start` (`NRST`).

## Primary-source verification status (design §19)

| Item | Status | Source / Citation |
|---|---|---|
| H723 Flash (`0x08000000`, 1 MB) & RAM base addresses (`ITCM`, `DTCM`, `AXISRAM`, `D2`, `SRAM4`, `BKPSRAM`), `UID_BASE` | Verified | `STMicroelectronics/cmsis-device-h7` `v1.10.8` `Include/stm32h723xx.h` |
| Cortex-M7 revision (`__CM7_REV = 0x0110U`, not r0p1) & FreeRTOS port (`ARM_CM4F`) | Verified | `stm32h723xx.h` + `FreeRTOS-Kernel` `V11.3.3` `portable/GCC/ARM_CM7/ReadMe.txt` |
| ST CMSIS Core `5.9.0_fix_620` patch scope | Verified | `STMicroelectronics/cmsis-core` `v5.9.0_20250520` `Include/cachel1_armv7.h` matches `STM32CubeH7 v1.13.1` (`CMSIS_5#620` fix in `SCB_DisableDCache`); other 6 core headers match `ARM-software/CMSIS_5 5.9.0` |
| H723 (`DEV_ID 0x483`) flash wait states (`VOS0` 210–275 MHz = 3 WS) | Verified | `STMicroelectronics/stm32h7xx-hal-driver` `v1.11.7` `Src/stm32h7xx_ll_utils.c` (`LL_SetFlashLatency`) |
| WeAct MiniSTM32H723 V1.2 hardware (LDO + 2.2 µF VCAP, 25 MHz HSE, no VBUS pin, `PE3` LED, `PC13` K1) | Verified (M3b) | [phase-m3b.md](phase-m3b.md) / `STM32H7xx SchDoc V12.pdf` |
| AN2606 H72x/73x ROM bootloader entry address (`0x1FF09800` candidate) & RAM footprint | **Partially verified** (bench confirmation pending) | AN2606 Pattern 10 for STM32H72xxx/STM32H73xxx: `0x1FF09800` entry, 16 KB RAM from `0x24000000`, USB DFU / USART / I2C / SPI / FDCAN (exact PDF revision not offline-inspected; confirm on board in Step 7 bench check 6) |
| RM0468 citations: `WRHIGHFREQ` thresholds, memory map below `0x20000000`, system reset stops software-started IWDG (`IWDG1_SW = 1`), and D2 `SRAM1/2` / `SRAM4` reset clock state | **Partially verified** (bench confirmation pending for IWDG) | `FLASH_ACR` (`WRHIGHFREQ` Table 17 / `LL_SetFlashLatency` + `LL_FLASH_PROGRAMMING_DELAY_3`); RM0468 §2.3 (`0x20000000` DTCM base, unmapped adjacent space Reserved, enforced by MPU Region 0 4 GB no-access); RM0468 §50 (IWDG stops only on system/power reset; confirm in Step 7 bench check 6); `stm32h723xx.h v1.10.8` (`RCC_AHB2ENR_D2SRAM1EN`/`2EN` required for D2 SRAM1/2, `SRAM4` on `AHB4` enabled out of reset) |
| DS13313 & RM0468 complete H723 reset pin states (pins pulled/driven after reset) | **Verified** | DS13313 / RM0468 / AN5419: SWJ-DP defaults — `PA13` (SWDIO), `PA15` (JTDI), `PB4` (NJTRST) input w/ pull-up; `PA14` (SWCLK) input w/ pull-down; `PB3` (JTDO) floating; `NRST` weak pull-up; `BOOT0` external 10 kΩ pull-down on WeAct V1.2; all other GPIOs analog/High-Z |
| Board option bytes (`TCM_AXI_SHARED`, `BOOT_ADD0`, `RDP`, `IWDG1_SW`) | **Open** | Read-only check via `STM32_Programmer_CLI -ob displ` in Step 7 (bench check 1), logged in `plans/hardware-log.md` |

## Checklist

- [x] **Step 1:** Branch `multi_controller-phase-m6` from `origin/main`, create `phase-m6.md`, link in `roadmap.md`, edit M6/M7 scopes for Proposals 15–17, mark M3b `merged` and M6 `in progress` in `status.md`, update decision range and add `D-85` in `decisions.md`.
- [x] **Step 2:** Arm GNU Toolchain `14.3.rel1` in `config.py`, `setup_linux.sh`, `setup_windows.py`, `toolchains.py`; `native` input `firmware/platforms/stm32` + `fw-h723` check, `image-arm`, `CI_JOBS`, and `ci.yml` (`fw-h723` + `release`); tests in `test_setup_windows.py` and `validate_tests/`. User installs Windows toolchain via `python tools/setup_windows.py arm` before Step 5 `fw-h723` build.
- [x] **Step 3:** Vendor `cmsis_core` (`STMicroelectronics/cmsis-core` `v5.9.0_20250520`), `cmsis_device_h7` (`v1.10.8`), `stm32h7xx_hal_driver` LL (`v1.11.7`), and `freertos_kernel` (`V11.3.3` + `ARM_CM4F`); `vendor.py --check` & `verify-upstream`; create `firmware/targets/stm32h723/notices/notices.json` + `THIRD_PARTY_NOTICES.txt` and wire into `plan_gen`.
- [x] **Step 4:** Shared `firmware/platforms/stm32/` (`README.md`, `cmake/arm-none-eabi.cmake`, pure `boot/` library with versioned `HandoffBlock`, `isValidAppVectorTable`, `LedCode`, and checked `ClockPlan`, plus `cortex_m7/` MPU, caches, ECC flush, fault trampolines, and `jumpToVectorTable`); native unit tests in `firmware/test/native/test_stm32_boot.cpp` + `CMakeLists.txt`.
- [x] **Step 5:** `firmware/targets/stm32h723/` (`README.md`, single-source `memory_map.json` + generated linker memory / C++ header, `loader.ld`/`app.ld` with bottom-DTCM main stack, `target_config.hpp`, `FreeRTOSConfig.h`, `startup_init.cpp`, `clocks.cpp` with HSI switch + pre-switch dividers + RCC query helpers, `board_io.cpp`, sector-0 loader with early POR/BOR & DFU-magic check, FreeRTOS + ~4 s IWDG + `UDF #0` minimal app, `CMakeLists.txt` with `SYSTEM` vendor includes and warning-free `fw-h723`). Verify `python tools/validate.py --only fw-h723 --force`.
- [x] **Step 6:** `tools/bench_fw.py h723` (`DRIVELINK_STM32_PROGRAMMER_CLI`, `memory_map.json`, separate `bench-h723.lock`, `--start`/`--no-start`, `--loader-only`, `--erase`, `--read-option-bytes`, `--dry-run`) + `test_bench_fw.py`; `docs/adding-a-target.md`; update `docs/development.md`, `firmware/README.md`, `design.md` §8.3/§19, and primary-source citations above.
- [ ] **Step 7:** Local checks (`fw-h723` and `quick`, zero warnings, inspect `build/validate/summary.json`); all 7 WeAct MiniSTM32H723 bench runs logged in `plans/hardware-log.md` and `plans/hardware-checklist.md`; `status.md` handoff (`in review`, PLL1Q/SPI1 note, UID MPU note); PR into `main` with `ci:full`.
