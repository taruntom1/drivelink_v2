# Adding a main-controller target

A new MCU family or board target shares the repo's pure libraries (`protocol/`,
`hwcaps/`) and reuses peripheral IP drivers under `firmware/platforms/`.
Following this checklist keeps every target's flash/RAM map single-sourced,
zero-warning in CI, and tracked in validation and notices.

## 1. Hardware capabilities & vendored SDK

- [ ] Add the MCU and board definitions under `hwcaps/defs/mcus/` and
      `hwcaps/defs/boards/`, then run `python tools/hwcaps/gen.py` and
      `python tools/hwcaps/gen.py --check`.
- [ ] Pin only the required third-party SDK/RTOS files in `vendor/MANIFEST`,
      verify against upstream tags/commits (`python tools/vendor.py --check`
      and `verify-upstream`), and never patch vendored files.
- [ ] Add `firmware/targets/<target>/notices/notices.json` listing only the
      components actually linked into the target images, generate
      `THIRD_PARTY_NOTICES.txt` via `host/gui/notices/gen_notices.py`, and
      register the notice pair in `tools/dev.py` (`NOTICES`) and
      `tools/validation/plans.py` (`plan_gen`).

## 2. Shared platform code & pure tests

- [ ] Put pure C++20 boot/protocol helpers under `firmware/platforms/<platform>/boot/`
      and wire them into `firmware/test/native/CMakeLists.txt` with unit tests
      covering the loader-app handoff, vector-table validation, fault codes,
      and checked `constexpr` clock/flash wait-state derivation.
- [ ] Keep target-independent silicon/CPU code (e.g. MPU, caches, ECC flush,
      fault trampolines, bootloader jump) under `firmware/platforms/<platform>/`
      without duplicating logic across targets.

## 3. Target layout, clocks & startup (`firmware/targets/<target>/`)

- [ ] Define flash partitions, RAM regions, main stack sizes, and retained
      handoff offsets once in `memory_map.json`; generate the linker memory
      fragment and C++ header from CMake and read the same JSON from flashing
      and packaging tools.
- [ ] Put the main stack where overflow traps safely (or add an MPU guard) and
      place the FreeRTOS heap explicitly in bulk DMA-capable RAM if DTCM is
      reserved for CPU-only data.
- [ ] Isolate vendored C sources in their own CMake targets without `-Werror`,
      mark vendor include directories as `SYSTEM`, and compile all first-party
      targets with `-Wall -Wextra -Werror` and zero warnings in build output.
- [ ] Add `firmware/targets/<target>/README.md` documenting the flash/RAM
      partition, MPU attributes, clock tree, status/fault blink codes, and local
      build and flash commands.

## 4. Validation, CI & bench tooling

- [ ] Add the cross-toolchain setup to `tools/setup_linux.sh` and
      `tools/setup_windows.py` (`tools/validation/toolchains.py`).
- [ ] Add the build check in `tools/validation/checks.py`, `plans.py`,
      `ci_affected.py`, `ci_images.py` (when a new container profile is needed),
      and `.github/workflows/ci.yml` with a unit test covering check inputs.
- [ ] Add a subcommand to `tools/bench_fw.py` reading `memory_map.json` with a
      per-board lock file (separate from other boards' locks), plus unit tests
      in `tools/tests/test_bench_fw.py`.
- [ ] Run the new validation check locally on Windows (and document bare-board
      verification criteria in [docs/bench.md](bench.md) and
      [plans/hardware-checklist.md](../plans/hardware-checklist.md)).
