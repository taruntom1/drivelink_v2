# M3a — `hwcaps` Core Library, Checker, `vendor/` Tool & MCU Generator

Next: Done. M3a is in review in [#228](https://github.com/drivelinkorg/drivelink_v2/pull/228).

M3 splits into M3a and M3b (~5,300–7,200 non-generated lines combined; above the ~4,000-line split threshold in [roadmap.md](roadmap.md)). M3a builds the shared pure C++20 `hwcaps` library, resource checker, registry, `vendor/` manifest/fetch tool with `STM32_open_pin_data`, and the MCU-table generator. Estimate: ~3,000–3,800 non-generated lines. Difficulty 7, importance 9.

## Agreed decisions

- **Split M3 into M3a and M3b.** M3a covers `hwcaps/` core library, checker, registry, `vendor/` tool + `STM32_open_pin_data`, MCU-table generator, and native tests. M3b covers board YAML + generator + 4 board files, `protocol/defs/` type-need annotations, S3 `gpio_policy`/IMU switch-over, notices updates, ROS/Debian packaging, and the S3 bare bench suite.
- **`hwcaps/test/` joins `native`** (`firmware/test/native/CMakeLists.txt`, matching `protocol/test/`, with `-Wall -Wextra -Werror` and `--wrap=malloc` zero-allocation verification). M3b also builds `hwcaps` under strict C++20 without extensions in `aux-native`.
- **Vendored STM32 MCUs:** `STM32H723VGT6` and `STM32F411CEU6` from `STMicroelectronics/STM32_open_pin_data` (4 XMLs + `LICENSE`), alongside the hand-written `ESP32-S3` MCU spec.
- **WeAct MiniSTM32H723 board overlay (for M3b):** reserve soldered/system pins (HSE `PH0`/`PH1`, LSE `PC14`/`PC15`, SWD `PA13`/`PA14`, USB `PA11`/`PA12`, SPI1 flash `PB3`/`PB4`/`PD6`/`PD7`, OSPI1 flash `PB2`/`PB6`/`PD11`–`PD13`/`PE2`, LED `PE3`, User Key `PC13`); keep TFT LCD (`PE10`–`PE14`), MicroSD (`PC8`–`PC12`, `PD2`), and 14 DCMI header pins usable with `BoardUsed` + labels, and flag `PA15` `UnsafeAtReset`.

## References verified during planning

- `STMicroelectronics/STM32_open_pin_data` is licensed under **BSD-3-Clause** (`LICENSE`), pinned at tag `STM32CubeMX-DB.6.0.190` / commit `45c04599e2e0a788c5ed9b6218dc5a28a36041f7`.
- Encoder-capable STM32 timers (CH1 & CH2 hardware encoder interface mode):
  - RM0468 (`STM32H723VGT6`): `TIM1`, `TIM2`, `TIM3`, `TIM4`, `TIM5`, `TIM8`, `TIM23`, `TIM24` (`TIM12`–`TIM17` PWM-only; `TIM6`/`TIM7` basic).
  - RM0383 (`STM32F411CEU6`): `TIM1`, `TIM2`, `TIM3`, `TIM4`, `TIM5` (`TIM9`–`TIM11` PWM-only).

## Checklist

- [x] **Step 1:** Branch `multi_controller-phase-m3a` from `origin/main` (`e198b5f`), record `phase-m3a.md`, update `roadmap.md` and `status.md` (marking M2a `#226` `merged`).
- [x] **Step 2:** Add `vendor/.gitattributes`, `vendor/README.md`, `vendor/MANIFEST`, `tools/vendor.py` (`--check`, `fetch`, `verify-upstream`), and `tools/tests/test_vendor.py`. Fetch and verify `STM32_open_pin_data` (`LICENSE`, H723 + F411 MCU & GPIO modes XMLs). Verify `tools/vendor.py --check`, `verify-upstream`, and `test_vendor.py`.
- [x] **Step 3:** Add `hwcaps/defs/registry.yaml`, `hwcaps/defs/mcus/{esp32s3,stm32h723vgtx,stm32f411ceux}.yaml`, `tools/hwcaps/` generator (`model.py`, `stm32_xml.py`, `emit_cpp.py`, `gen.py`), and `tools/hwcaps/tests/test_gen.py`. Generate and commit `registry.hpp`, `mcus.hpp`, and `mcu_*.cpp`. Verify `tools/hwcaps/gen.py --check` and generator tests.
- [x] **Step 4:** Add `hwcaps/CMakeLists.txt`, `hwcaps/README.md`, pure C++20 headers (`types.hpp`, `mcu.hpp`, `board.hpp`, `checker.hpp`, `registry.hpp`), and stack-only implementation (`src/mcu.cpp`, `src/checker.cpp`).
- [x] **Step 5:** Add `hwcaps/test/{test_registry,test_mcus,test_checker}.cpp` (including `--wrap=malloc` zero-allocation checks), wire into `firmware/test/native/CMakeLists.txt`, update `tools/validate.py` (`plan_gen()` + `native` inputs), `tools/tests/test_validate.py`, `tools/version.py`, and `docs/development.md`.
- [x] **Step 6:** Run `python tools/vendor.py verify-upstream stm32_open_pin_data`, `python tools/validate.py --only gen`, `python tools/validate.py --only native`, and `python tools/validate.py quick` (all zero warnings). Update `status.md` (handoff note + `in review`) and `phase-m3a.md`, push, and open the PR into `main`.

## Evidence

- `python tools/vendor.py verify-upstream stm32_open_pin_data` passed at `6a155d8` (exact SHA-256 and byte match against `STMicroelectronics/STM32_open_pin_data` commit `45c04599e2e0a788c5ed9b6218dc5a28a36041f7`).
- `python tools/validate.py quick --force` passed at `6a155d8` (`dirty: false`, zero warnings): `gen` (145 s, including `vendor.py --check`, `tools/hwcaps/gen.py --check`, `tools/hwcaps/tests`, `tools/tests` [385 tests], `version.py --check`), `hil-unit` (11 s), `native` (157 s), `aux-native` (168 s), and `host-win` (682 s).
- `firmware/test/native/build/ucrt64/native_tests.exe -tc="*hwcaps*"` passed 8/8 test cases (159 assertions), including `--wrap=malloc` zero-allocation checks via `core_os::realtimeViolations()`.
- Strict C++20 syntax check (`g++ -std=c++20 -pedantic-errors -Wall -Wextra -Werror -Ihwcaps/include -fsyntax-only`) passed on all `hwcaps/src/*.cpp` and `hwcaps/mcus/*.cpp`.
- No bench run required for M3a (ESP32-S3 firmware is unchanged; S3 switch-over and bare bench suite belong to M3b).
