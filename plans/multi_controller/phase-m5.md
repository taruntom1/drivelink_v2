# M5 — Retire the S3 console

Next: Step 3 — Silence S3 console & strip ESP_LOGx / DIAG_* text / LINK_LOG*

Estimate: ~1,400–1,600 changed lines excluding generated files. Difficulty 4, importance 5.

## Decisions

1. **Retire `diag.stack_log_s` (`0x0022`) completely:** mark `retired: true` in `protocol/defs/system.yaml`, regenerate outputs, remove from `core`, `core_os`, `diag`, native tests, docs, and `cli-golden.json`, and switch `host/test/aux_hil_bench.py` main-board stack checks to `cli task-stats`.
2. **Silence S3 console & strip logs across `firmware/`:** set `CONFIG_ESP_CONSOLE_NONE=y`, `CONFIG_ESP_CONSOLE_SECONDARY_NONE=y`, `CONFIG_LOG_DEFAULT_LEVEL_NONE=y`, and `CONFIG_BOOTLOADER_LOG_LEVEL_NONE=y` in `firmware/targets/esp32s3/sdkconfig.defaults`, drop `esp_vfs_console`, `CONFIG_DIAG_CONSOLE_LOG`, `sdkconfig.ci.nolog`, `diag_log.hpp`, `bench_affinity.hpp`, and `firmware/test/native/shim/esp_log.h`, and strip `ESP_LOGx`/`LINK_LOG*` from `firmware/components/`, `firmware/platforms/esp_idf/`, and `firmware/targets/esp32s3/main/` (leaving `aux_controller/` and standalone `firmware/test/uart_comm/main/` untouched).
3. **Retire main console from HIL inventory & dev tools:** remove `MainBoard.console`, `'console'` from `KNOWN_TAGS`, the main `console` fixture in `host/test/hil/conftest.py`, main-console handling in `tools/hil.py`, and `tools/dev.py fw monitor` (plus the VS Code monitor task and `consolePort` input); keep `aux_console` and `host/test/bench/console.py` for the COM5 aux devkit.
4. **CI `firmware` job:** retire `fw-nolog` and keep `CI_JOBS['firmware']` running only `fw-s3-hil-app` (`firmware-package` already runs the zero-warning S3 main build via `fw-s3-package`).

## Checklist

- [x] **Step 1 — Branch & phase tracking.** Create `multi_controller-phase-m5` from `origin/main`, record `phase-m5.md`, link it in `roadmap.md`, and update `status.md` (`M4 promote` → `merged`, `M5` → `in progress`, D: 4 / I: 5).
- [x] **Step 2 — Retire `diag.stack_log_s` (`0x0022`).** Mark `0x0022` retired in `protocol/defs/system.yaml`, regenerate `protocol/` and `docs/`/`guide/` data, remove `kDiagStackLogS` / `DiagTiming::StackLogS` / `stackLogPeriodS()` from `core`, `core_os` (IDF + native), and `diag`, update `test_core_system_settings.cpp`, `docs/protocol/core.md`, and `host/test/fixtures/cli-golden.json`. *Tests:* `gen`, `native`, `host-win` (`host-cli-golden`).
- [ ] **Step 3 — Silence S3 console & strip `ESP_LOGx` / `DIAG_*` text / `LINK_LOG*`.** Update `sdkconfig.defaults`, delete `sdkconfig.ci.nolog`, remove `esp_vfs_console` and the `DIAG_CONSOLE_LOG` loop in `firmware/targets/esp32s3/CMakeLists.txt`, remove `DIAG_CONSOLE_LOG` from `diag/Kconfig`, replace `diag_log.hpp` with portable text-free 4-arg `DIAG_ERROR`/`DIAG_WARN` in `diag.hpp`, delete `bench_affinity.hpp`, clean `main.cpp` and `periodic_task_idf.cpp` (preserving `bench_initial`/`bench_after` for `GetTaskStats`), remove `LINK_LOG*` and `link_log.hpp`, strip `ESP_LOGx` and unused `log` CMake dependencies from `firmware/platforms/esp_idf/`, delete `firmware/test/native/shim/esp_log.h`, and update component READMEs. *Tests:* `native`, `fw-s3` (+ `idf.py size-components`), `fw-s3-hil-app`, `aux-s3` at zero warnings.
- [ ] **Step 4 — Retire `fw-nolog`, CI job cleanup & remove `fw monitor`.** Remove `fw-nolog` from `tools/validation/`, `tools/validate.py`, `.github/workflows/ci.yml`, and `.vscode/tasks.json`, remove `fw monitor` from `tools/dev.py` and `.vscode/tasks.json`, and update `tools/tests/test_dev.py` and `tools/tests/validate_tests/`. *Tests:* `gen` (`CiJobsTest`, `TasksTest`, `validate_tests`, `test_dev.py`).
- [ ] **Step 5 — HIL inventory, harness, bench scripts, agent & JTAG cleanup.** Remove `MainBoard.console` and `'console'` tag from `inventory.py` and `docs/bench.example.toml`, remove main `console` fixture from `conftest.py` and `tools/hil.py`, switch `host/test/aux_hil_bench.py` main stacks to `cli task-stats`, update unit tests (`test_inventory.py`, `test_runner.py`, `test_aux_hil_bench.py`), update `host/agent` port descriptions/udev comments/tests, update `tools/jtag.py` help text and smoke script `--stack-wait` comments. *Tests:* `hil-unit`, `host-win`, `agent` (WSL if available).
- [ ] **Step 6 — Firmware rules, docs & user guide.** Update `firmware/CLAUDE.md`, `firmware/components/CLAUDE.md`, `firmware/targets/esp32s3/main/CLAUDE.md`, `firmware/test/CLAUDE.md`, `docs/bench.md`, `docs/development.md`, `docs/adding-a-module.md`, `docs/protocol/framing.md`, `host/README.md`, `host/test/bench/README.md`, `guide/src/content/docs/pi/agent.mdx`, `guide/src/content/docs/troubleshooting.mdx`, and `plans/hil_automation/status.md`. *Tests:* `gen`, `guide` (if Node 22 is available).
- [ ] **Step 7 — Local gate, S3 bench runs & PR closeout.** Run local checks and `quick`, run S3 `bare` and `bare-bench` suites without COM4 console capture plus `tools/jtag.py info` check, restore board, log in `plans/hardware-log.md` and `plans/hardware-checklist.md`, update `status.md` (`in review` + handoff), and open the PR into `main`.

## Gate & Exit Criteria

- **Gate:** CI (every job runs because `tools/validation/` and `.github/workflows/ci.yml` change), local `gen`, `native`, `aux-native`, `hil-unit`, `fw-s3`, `fw-s3-hil-app`, `aux-s3`, `host-win`, `quick` (plus `agent`/`guide` as local environment allows), and S3 `bare` + `bare-bench` suites with no COM4 console capture.
- **Exit criteria:**
  - Zero `ESP_LOGx`, `DIAG_*` text, `LINK_LOG*`, `DIAG_CONSOLE_LOG`, `esp_vfs_console`, or `diag.stack_log_s` in S3 main firmware (`firmware/components/`, `firmware/platforms/esp_idf/`, `firmware/targets/esp32s3/`).
  - `fw-nolog` retired from `tools/validation/`, `.github/workflows/ci.yml`, `.vscode/tasks.json`, and docs.
  - S3 `bare` and `bare-bench` suites pass without COM4 console capture, `tools/jtag.py info` attaches over native USB, and the board is restored and logged.
  - PR opened into `main` with `phase-m5.md`, `status.md`, and bench logs updated.
