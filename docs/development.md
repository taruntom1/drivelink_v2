# Development commands and validation

Run commands from the repository root unless a section says otherwise.
This is the operational reference; agent constraints stay in the scoped
`CLAUDE.md` files. Host build and usage details are in [host/README.md](../host/README.md).

## Commands

**All the checks, one command** (from the repository root, in any shell; it exports ESP-IDF itself):

```bash
python tools/validate.py quick             # generator, native and aux native tests, this OS's host tests; no IDF
python tools/validate.py full              # every check, as CI runs them (30 to 45 min; never required, CI is the gate)
python tools/validate.py --only fw-nolog   # one check (--list names them)
```

It defaults locally to `--concurrency builds` (overlapping independent builds while keeping tests serial), skips a check whose code is unchanged since it passed, and writes per-check logs and a summary to `build/validate/`. See [Validation](#validation-toolsvalidatepy) below. The commands below are the ones it runs, for working on one build by hand.

**Export ESP-IDF first** (for `idf.py` by hand; `tools/validate.py` does this itself). In PowerShell: `. $HOME\esp\v5.5.2\esp-idf\export.ps1`. On this machine two things go wrong:
- The IDF Python env is built for Python 3.11. If `export.ps1` reports a missing `py3.14` env, put `C:\Espressif\tools\idf-python\3.11.2` first on `PATH` and export again.
- The shell's `IDF_TOOLS_PATH` points at `~\.espressif\Espressif`, which has no `python_env` (the env is under `~\.espressif`). `export.ps1` then fails with "ESP-IDF Python virtual environment ... not found", and `idf.py` is not found.

Shell state does not persist between agent tool calls, so run everything in one PowerShell call:

```powershell
$env:IDF_TOOLS_PATH = "$HOME\.espressif"; $env:PATH = "C:\Espressif\tools\idf-python\3.11.2;" + $env:PATH; . $HOME\esp\v5.5.2\esp-idf\export.ps1 *> $null; idf.py -C firmware/targets/esp32s3 build
```

**Firmware:**

```bash
idf.py -C firmware/targets/esp32s3 build                 # target esp32s3, from sdkconfig.defaults
idf.py -C firmware/targets/esp32s3 build flash monitor
idf.py -C firmware/targets/esp32s3 menuconfig            # every component tunable is under its Kconfig menu
idf.py -C firmware/targets/esp32s3 fullclean             # when target or config changes leave the build inconsistent
idf.py -C firmware/test/uart_comm build  # the HIL test app
```

The no-log variant (`CONFIG_DIAG_CONSOLE_LOG=n`) is the one build run from inside `firmware/targets/esp32s3/`, because `-C` with `-B` splits the variant's paths:

```bash
idf.py -B build_variant -D SDKCONFIG=build_variant/sdkconfig -D SDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.ci.nolog" build
```

**ESP32-S3 aux target** (`aux_controller/targets/esp32s3`, [README](../aux_controller/targets/esp32s3/README.md)): one build per board file, each in its own directory, from inside the target as `aux-s3` builds them:

```bash
idf.py -B build/spi -D SDKCONFIG=build/spi/sdkconfig -D SDKCONFIG_DEFAULTS=sdkconfig.defaults build
idf.py -B build/i2c -D SDKCONFIG=build/i2c/sdkconfig -D SDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.board_i2c" build
idf.py -B build/spi -D SDKCONFIG=build/spi/sdkconfig -p COM5 flash monitor
```

**STM32H723 target** (`firmware/targets/stm32h723`, [README](../firmware/targets/stm32h723/README.md)): bare-metal CMake + Ninja build for `drivelink_h723_loader` and `drivelink_h723_app` using the pinned Arm GNU Toolchain (`14.3.rel1`). First install the Windows toolchain once (`python tools/setup_windows.py arm`), then build and flash:

```powershell
python tools/validate.py --only fw-h723
python tools/bench_fw.py h723 --start
```

**Native unit tests** (no IDF export needed; CMake 3.20+, a C++23 compiler,
Ninja and Python 3 with PyYAML). On Windows, run:

```powershell
python tools/validate.py --only native --force
```

The validator explicitly uses `C:\msys64\ucrt64\bin\gcc.exe` and `g++.exe`
(MSYS2 UCRT64 GCC 16.2), Qt's CMake/CTest and Ninja, and builds in
`firmware/test/native/build/ucrt64/`. It puts the UCRT64 runtime DLLs first
on the check's PATH. It never falls back to Strawberry or Qt's MinGW compiler;
keep their build directories separate. To run one test by hand:

```powershell
$env:PATH = 'C:\msys64\ucrt64\bin;' + $env:PATH
firmware/test/native/build/ucrt64/native_tests.exe -tc="*SetTiming*"
```

On Linux (including the `ubuntu:26.04` native-tests CI container):

```bash
cmake -S firmware/test/native -B firmware/test/native/build -G Ninja
cmake --build firmware/test/native/build
ctest --test-dir firmware/test/native/build --output-on-failure
firmware/test/native/build/native_tests -tc="*SetTiming*"    # one test (doctest filter)
```

**Aux native tests** (the aux firmware common code in `aux_controller/common/`,
[README](../aux_controller/common/README.md), and the S3 target's board files
and pure helpers): their own CMake project,
C++20 without extensions as the aux targets build it, with the same
compilers and tools as the native tests (`build/ucrt64/` on Windows).

```powershell
python tools/validate.py --only aux-native --force
```

```bash
cmake -S aux_controller/test/native -B aux_controller/test/native/build -G Ninja
cmake --build aux_controller/test/native/build
ctest --test-dir aux_controller/test/native/build --output-on-failure
```

**Definitions & `hwcaps`** (after editing anything in `protocol/defs/`, `hwcaps/defs/`, or `vendor/MANIFEST`, regenerate and commit the outputs; the generators need PyYAML, which the IDF Python env and this machine's Python both have):

```bash
python tools/gen/gen.py            # regenerate protocol headers and docs
python tools/gen/gen.py --check    # what CI runs
python -m unittest discover -s tools/gen/tests

python tools/hwcaps/gen.py         # regenerate hwcaps registry and MCU tables
python tools/hwcaps/gen.py --check # what CI runs
python -m unittest discover -s tools/hwcaps/tests

python tools/vendor.py --check     # verify vendored files against vendor/MANIFEST
```

**Hardware-in-the-loop and smoke tests** (from `firmware/test/uart_comm/`, after `pip install -r requirements.txt`; the board and its ports are in [bench.md](bench.md)):

```bash
pytest pytest_uart_comm.py --port COM3                           # needs the HIL test app flashed
pytest pytest_uart_comm.py --port COM3 -k test_echo_max_payload   # one test
python smoke_protocol_firmware.py --port COM3                      # needs the main firmware flashed
```

**Build traps:**
- **Only what `main` requires is built.** `firmware/targets/esp32s3/CMakeLists.txt` sets `COMPONENTS main esp_vfs_console`, so an IDF component is compiled only when a `REQUIRES` or `PRIV_REQUIRES` chain from `main` reaches it. A missing requirement fails the build with a header that is not found. A component that is only linked in drops out without an error: `esp_vfs_console` is named because without it the console leaves the USB-Serial-JTAG driver for the ROM's output routine. After changing a requirement, compare `idf.py -C firmware/targets/esp32s3 size-components` with the output from before.
- **A changed Kconfig default doesn't reach an existing `sdkconfig`.** After a pull that changes one, delete `firmware/targets/esp32s3/sdkconfig` and `firmware/test/uart_comm/sdkconfig` before building, or the old values stay.
- **Restoring an older sdkconfig.** A copied backup may retain its old timestamp, so Ninja can leave the bench settings in generated headers. Run `idf.py -C firmware/targets/esp32s3 reconfigure build flash` when restoring normal firmware; check `firmware/targets/esp32s3/build/config/sdkconfig.h` and verify bench commands are refused on the board.
- **Zero warnings.** The builds have none today, and CI fails on any.
- **Concurrency levels (`--concurrency`).** In F4a three IDF builds ran together, and a timing-sensitive native test failed under the load. `tools/validate.py` therefore provides three levels: `serial` (one check at a time; the CI default), `builds` (the local default: independent `build` steps overlap up to `--max-builds`, while `test` steps take a global lock and never overlap), and `full` (opt-in: `test` steps overlap too). Checks that share a build directory (`fw-s3` and `fw-s3-package` on `firmware/targets/esp32s3/build`) or shared cache (`linux-deps`, `docker-ros-jazzy`) lock against each other. When running commands by hand, keep builds and timing-sensitive tests separated the same way.
- **A compiler crash in an IDF file.** Cold builds on this machine used to stop with `internal compiler error: Segmentation fault` (`during RTL pass: ira`) in IDF's `esp_lcd_panel_rgb.c`. The firmware no longer compiles that file. If another IDF file crashes the compiler, run the build again and Ninja resumes. `tools/validate.py` retries once and says so in the result.
- **A new pure source file** must also be added to `firmware/test/native/CMakeLists.txt` (see [test rules](../firmware/test/CLAUDE.md)).

## VS Code tasks (`tools/dev.py`)

The committed `.vscode/tasks.json` covers the everyday commands (Terminal, Run
Task). Ctrl+Shift+B lists the build tasks and "Run Test Task" the test tasks.
Compiler errors go to the Problems panel. Open the repository root as the folder.

| Area | Tasks |
|---|---|
| Firmware | `Firmware build`, `Firmware flash`, `Firmware flash debug`, `Firmware monitor`, `Firmware menuconfig`, `Firmware size`, `Firmware fullclean` |
| [JTAG](#jtag-debugging-toolsjtagpy) | `JTAG server`, `JTAG stop`, `JTAG info`, `JTAG backtraces`, `JTAG tasks`, `JTAG decode panic` |
| Host | `Host configure`, `Host build`, `Host tests`, `Host tests (filter)`, `GUI on vdev`, `GUI on board`, `GUI`, `vdev`, `vdev reset state`, `CLI info on board`, `CLI status on board` |
| Checks | `Native tests`, `Validate quick`, `Validate full`, `Validate one check` |
| Generated files | `Generate definitions`, `Generate GUI theme`, `Generate notices`, `Generate check` |
| User guide | `Guide setup`, `Guide build`, `Guide serve` |
| Packages | `Package firmware`, `Package Windows installer` (Windows only), `Package deb` |
| Release | `Release version` |

- **Ports are asked**, with this bench's as the default (COM3 protocol and flash,
  COM4 console). For the flash tasks the prompt is also the confirmation: Escape
  cancels. They run `tools/bench_fw.py`; `Firmware flash debug` needs `Firmware
  flash` afterwards ([guarded bench builds](#guarded-bench-builds)).
- **`tools/dev.py`** runs what has no tool of its own, from any shell:
  `python tools/dev.py --help`. It sets up ESP-IDF, Qt and the guide dependencies with
  `validate.py`'s code. On Linux, export ESP-IDF first and start VS Code from that shell.
- **`GUI on vdev`** builds both programs, starts a vdev on port 8765 and stops it
  when the GUI closes. The vdev's state and that GUI's settings are kept in
  `build/dev/`. Only one vdev may run at a time, as two would share the state.
- **`Firmware monitor`** does not reset the board when it opens (`--no-reset`). It
  holds the console port; close it as [bench.md](bench.md#serial-traps) describes.
- A new task also goes into the table above; `gen` checks it
  (`tools/tests/test_dev.py`).

## Build and preview the user guide

The user guide under `guide/` is built with Astro 5 + Starlight and requires
Python 3 (with PyYAML) plus Node.js 22 (`node` and `npm`).

From the repository root on Ubuntu:

~~~sh
sudo sh tools/setup_linux.sh guide
npm --prefix guide ci
python3 tools/guide.py build
python3 tools/guide.py serve
~~~

On Windows (with Python 3 + PyYAML and Node 22 on `PATH`):

~~~powershell
npm --prefix guide ci
python tools/guide.py build
python tools/guide.py serve
~~~

Open `http://localhost:8000/drivelink_v2/`. This mount matches the GitHub Pages
project path and gives Chromium a secure context for Web Serial. The server
binds only to localhost. For interactive editing with hot reload, run
`python tools/guide.py prepare` once and then `npm --prefix guide run dev`.
Use `python tools/guide.py check` on existing output or run
`python tools/validate.py --only guide` to run the unit tests, build and check.
The guide’s writing rules are in [guide/CLAUDE.md](../guide/CLAUDE.md).

- `prepare` writes `guide/src/data/generated.json` from `VERSION`,
  `packaging/apt/FINGERPRINT`, `guide/screenshots.json` and `protocol/defs/`,
  and syncs vendored `esp-web-tools` scripts and third-party license notices
  into `guide/public/`.
- `build` runs `prepare`, executes `npm run build` in `guide/` (which also
  generates the Pagefind search index), stages `guide/dist/` atomically into
  `build/guide/` (override with `--out DIR`) and runs `check`. Sidebar entries
  live in `guide/astro.config.mjs`, pages in `guide/src/content/docs/`, and
  synced GUI color tokens in `guide/src/styles/gui-tokens.css` (run
  `python host/gui/theme/gen_theme.py` after updating Figma tokens).
- `build --screenshots DIR --firmware DIR` takes the scenario output (see
  [Shell screenshots](../host/gui/README.md#shell-screenshots)) and an
  extracted firmware package containing `flash_args.json` and the merged
  image. Use the scenarios listed in `guide/screenshots.json`. A local build
  without those inputs shows screenshot placeholders and the esptool fallback.
- To review the PC bench guide, render the scenario list with the packaged
  desktop app and vdev. Give `scenarios.py` the packaged `--gui`, `--vdev`
  and `--cli` paths. Its figures use mock hardware. Check the wiring diagram
  links with a keyboard and confirm the pin tables are visible in print.
- For the Pi journey, run the `remote-` entries in `guide/screenshots.json`
  with `host/gui/tests/remote_scenarios.py` on Linux. Pass the packaged
  `--gui`, `--agent`, `--vdev` and `--cli` paths and the same `--out` directory
  as the PC scenarios. The discovery screenshot uses simulated discovery.
  The other screens connect to the agent and a virtual device.
- Build the ROS install preview with `python tools/validate.py --only deb
  ros-deb ros-deb-install`. The last check installs from a test-signed
  repository and tests the launch and recovery with vdev behind the installed
  agent on both Jazzy and Lyrical. See the deferred rows in
  [hardware checklist](../plans/hardware-checklist.md) for the Pi
  UART and floor runs.
- `prepare` extracts module, result, detail, and diagnostic data from
  `protocol/defs/` via the protocol generator’s validated model (`tools/gen/model.py`)
  into `guide/src/data/generated.json` for `<ProtocolModules>` and `<ProtocolCodes>`.
  Edit definitions in their source files. See
  [Definitions](protocol/definitions.md) for regeneration of the wire reference.
- `build --release` requires both `--firmware` and `--screenshots`, the exact
  release firmware version, the public Pages apt URL, and the committed apt
  fingerprint. CI supplies the images and firmware packaged for the same tag.
- `combine --apt DIR --out NEW_DIR [--site DIR]` copies the signed apt tree and
  overlays the built guide (default `build/guide/`). It checks every path and
  SHA-256 digest under `dists/` and `pool/` and `drivelink-archive-keyring.asc`
  against the original tree, then runs `check`. CI runs apt verification on the
  result. Use `serve --site NEW_DIR` for a downloaded combined preview.
  CI previews use a temporary signing key. Try their apt instructions in a
  disposable Ubuntu environment.

## Validation (`tools/validate.py`)

One script holds the list of checks and their commands. CI calls it with `--only`, so a check runs the same way locally and in CI. It needs only Python 3 (with PyYAML for `gen`, `guide` and `native`), and runs from the repository root in any shell.

| Check | What it runs | Toolchain it sets up |
|---|---|---|
| `guide` | Guide unit tests (`guide/tests/test_build.py`), `tools/guide.py build` (prepare + Astro/Starlight build + Pagefind), and `tools/guide.py check` (links, anchors, alt text, duplicate IDs including SVG `<defs>`, local assets, apt path collisions) | Python 3 with PyYAML, Node 22 (`node`/`npm`), and `guide/node_modules` (`npm --prefix guide ci`) |
| `hil-unit` | Offline bench library, HIL pytest harness and runner tests | Python with pytest |
| `gen` | `gen.py --check`, `vendor.py --check`, `tools/hwcaps/gen.py --check`, `version.py --check` (every consumer names the root `VERSION`), the generator tests (`tools/gen/tests`, `tools/hwcaps/tests`), the script's own tests (`tools/tests`), `protocol.py`, the GUI `Theme` (`gen_theme.py --check` and its tests), the third-party notices (`gen_notices.py --check` for the GUI, the firmware and the CLI and agent packages' `host/notices/`, and its tests) | The Python that runs the script |
| `native` | Configure, build and ctest of `firmware/test/native` (C++23) | Windows: explicitly named MSYS2 UCRT64 GCC 16.2 and Qt CMake/CTest/Ninja, isolated `build/ucrt64/` and runtime PATH. Linux: GCC, CMake/CTest and Ninja from `PATH` |
| `aux-native` | Configure, build and ctest of `aux_controller/test/native` (C++20, no extensions): the aux common code, `hwcaps` built strictly, and the S3 target's board files (against the generated aux boards) and pure helpers | The same tools as `native` |
| `host-win` | The `windows-mingw` preset: build, ctest (including the offscreen GUI tests), `install_smoke.py`. Windows only | Qt's MinGW GCC 13.1.0 (version checked), CMake and Ninja, first on `PATH`; Qt 6.12.0 from `C:/Qt/6.12.0/mingw_64` |
| `installer` | `tools/package_win.py`: the `windows-mingw-release` preset, the `windeployqt` staging directory, its notices coverage and a self-contained smoke (Qt and MinGW off `PATH`), then the Inno Setup installer in `build/installer/`. Windows only | As `host-win`, plus Inno Setup 6 (`ISCC`): `winget install --id JRSoftware.InnoSetup -e` |
| `host-linux` | The `linux` preset (with the GUI against Ubuntu's Qt 6.10): build, ctest (not label `agent`), `install_smoke.py` | On Windows it runs inside WSL (the default distro, or `DRIVELINK_WSL_DISTRO`). It first runs `tools/setup_linux.sh --check host` and names the fix when a package is missing |
| `agent` | The `linux-no-gui` preset (GUI off): build `drivelink-agent`, then ctest with label `agent` (`agent-unit`, `agent-integration`: the agent against the vdev and the CLI). `host-linux` skips that label (`-LE agent`), so the tests run once | As `host-linux` (WSL on Windows, build in `~/.cache/drivelink/<worktree>/agent`), but it runs `tools/setup_linux.sh --check agent`: no Qt needed. Part of `quick` on Linux only |
| `deb` | `tools/package_linux.py`, the H3c packages for the Ubuntu release it runs on. It builds the `linux-release` preset (`linux-release-no-gui` where Ubuntu's Qt is below 6.10, so 24.04). Each package is staged under `/usr`: stripped programs, licence and notices in `/usr/share/<package>`, which minimised systems keep, unlike `/usr/share/doc`. The stages bundle no shared library. The staged programs are smoked, the agent with the shipped `agent.json` and then with a vdev device. The packages are `build/deb/<package>_<version>~ubuntu<release>_<arch>.deb`: `drivelink-cli`, `drivelink-agent` (with `host/agent/deploy/`) and, on 26.04, the GUI's `drivelink`. Depends is `dpkg-shlibdeps`' list plus what it cannot see: the QML modules and `drivelink-cli (= version)` for the GUI, `passwd` for the agent | As `host-linux` (WSL on Windows; the stage and build are in `~/.cache/drivelink/<worktree>/linux-release` there). Off Windows it checks the `tools/setup_linux.sh` profile the release needs (`host`, or `agent` without the GUI). Installing them is CI's `linux-install` job (`installed_packages_smoke.py`, `installed_gui_smoke.py --deb`) or `deploy_check.py` on a host with systemd |
| `apt-repo` | `tools/apt_repo.py` (H3d): builds the apt repository from the `deb` check's packages (`build/deb`, or the directory in `DRIVELINK_APT_DEBS`) with a throwaway key (`--complete` in CI for the architectures in `DRIVELINK_APT_ARCHES`, or both when unset), then `verify` checks it with apt itself, rootless: `apt-get update` clean, every package listed at its version and hash, the agent and CLI resolve for the host's suite, and a copy signed by another key, an unsigned copy and a changed index are refused. Layout and signing: [packaging/apt/README.md](../packaging/apt/README.md) | As `deb` (WSL on Windows; the repository is in `~/.cache/drivelink/<worktree>/apt-repo` there, `build/apt` elsewhere). Needs the `base` profile (gpg) and the `deb` check's packages |
| `ros` | `tools/ros_check.sh` builds the superbuild's agent, vdev and CLI, then runs `colcon build` over `protocol/`, `hwcaps/`, `host/libdrivelink` and `host/ros/*` with warnings as errors. `colcon test` runs hardware mapping and integration tests, recovery tests, and the installed bringup launch against vdev behind the agent. Outputs stay under the build directory | WSL on Windows (Lyrical, under `~/.cache/drivelink/<worktree>/ros`) and `build/ros` elsewhere with the installed ROS. Needs the `ros` profile |
| `ros-jazzy` | The `ros` steps on ROS 2 Jazzy (Ubuntu 24.04, GCC 13) in Docker: `tools/ros.Dockerfile` builds `drivelink-ros:jazzy` (`ros:jazzy` plus `setup_linux.sh ros`, cached by Docker), then each phase runs with the checkout mounted read-only and the build in the `drivelink-ros-jazzy` volume | Needs Docker (Docker Desktop on Windows; the check names the fix when it is stopped). CI runs `ros` in `ros:jazzy` instead |
| `ros-deb` | `tools/package_ros.py` stages the five ROS packages, runs Bloom and builds the Debian binaries. It checks the resulting names, versions and exact dependencies between the DriveLink ROS packages. Local packages go in `build/ros-debs/<distro>/` | Docker with the Lyrical and Jazzy images and the `ros-deb` profile. CI runs on the native amd64 and arm64 runners |
| `ros-deb-install` | Builds the Ubuntu 24.04 CLI and agent packages, combines them with the Ubuntu 26.04 `deb` output and the two `ros-deb` outputs, and signs the repository with a test key. It then installs from the signed repo and runs the bringup launch against the installed agent and vdev in both distros | Docker with clean ROS images. Locally run `--only deb ros-deb ros-deb-install` from Ubuntu 26.04 or Windows with WSL set up for the `deb` check. CI tests from the signed `apt-repo` artifact on each architecture |
| `fw-s3`, `fw-nolog`, `fw-s3-hil-app` | `idf.py build` of the firmware, its no-log variant and the HIL test app, each from inside its app, failing on any `warning:` | ESP-IDF: the caller's export if there is one. Otherwise, on Windows, `export.ps1` with the two fixes of this guide |
| `aux-s3` | `idf.py build` of the ESP32-S3 aux target twice, its SPI and its I2C board file (`build/spi`, `build/i2c` inside the target), failing on any `warning:` | As `fw-s3` |
| `fw-s3-package` | `idf.py reconfigure build` of the firmware (the version is read at configure time), then `tools/package_fw.py`: checks the app image's embedded version and project name, and writes `build/firmware/drivelink-firmware-<version>/` (a merged image for 0x0, the parts at their offsets, the OTA app, the ELF, `flash_args.json`, `README.txt`, `LICENSE.txt`, `NOTICE.txt`, `firmware/targets/esp32s3/notices/THIRD_PARTY_NOTICES.txt`, `SHA256SUMS`) | As `fw-s3` (esptool comes with ESP-IDF) |
| `fw-h723` | Configures and builds `firmware/targets/stm32h723` (`drivelink_h723_loader` and `drivelink_h723_app`) with Ninja and `arm-none-eabi-gcc`, failing on any `warning:` | Arm GNU Toolchain `14.3.rel1` (`tools/setup_windows.py arm` / `tools/setup_linux.sh arm`), CMake and Ninja |

- **Modes.** `quick` is `gen`, `hil-unit`, `native`, `aux-native` and the host check of this OS (on Linux also `agent`). `full` is every check. `--only` and `--skip` pick by name. The summary names the checks a run left out. A `full` run with nothing left out is the full gate. CI is a PR's gate, so a PR never needs a local `full` ([Checks before a PR](#checks-before-a-pr)).
- **Concurrency (`--concurrency`, `--max-builds`).** Checks run under one of three levels: `builds` (the local default), `serial` (one check at a time; the default when `CI` is set), or `full` (opt-in for fast iteration). Every `Step` has a `kind` (`build` or `test`, defaulting to `test`): configure, build, `idf.py build`, Bloom, package, and Docker image steps are `build`, while unit, integration, smoke, and verify steps are `test`. Under `builds`, up to `--max-builds` (default `2`) `build` steps from different checks overlap (each CMake build capped by `--jobs`, and each `idf.py build` taking one build slot), while `test` steps take a global lock and never overlap; under `full`, `test` steps overlap too. `Check.after` orders dependent checks (`apt-repo` waits for `deb`; `ros-deb-install` waits for `deb` and `ros-deb`), and `Check.locks` serializes checks that share directories or caches (`fw-s3` and `fw-s3-package` share `firmware/targets/esp32s3/build`; WSL checks share `linux-deps`; `ros-jazzy` and `ros-deb-install` share `docker-ros-jazzy`). Live result lines print as checks finish, per-check logs stay clean in `build/validate/<check>.log` (`-v` prefixes console lines with `[check] `), `--fail-fast` cancels unstarted checks while letting running steps finish, and `summary.txt` / `summary.json` keep `CHECKS` order via locked atomic writes. Within `host-win`, CTest runs one suite at a time so concurrent vdev processes do not compete for time on Windows CI runners. Within `host-linux`, CTest uses up to four workers. `host-concurrency` (`RUN_SERIAL`) and the separate `host-integration` step run alone on both platforms.
- **Unchanged checks are skipped.** A check that passed shows as `pass (unchanged)` until a file in its scoped inputs changes. `--force` runs it anyway.
  - A change under `plans/`, `.claude/`, `.agents/` or `.github/` reruns nothing. A change under `docs/` or to a `.md` file reruns `gen` (and `guide` when under `guide/`). Code changes rerun only the checks whose input paths cover the edited subsystem (`gen` always covers the whole checkout).
  - Passed checks are shared across worktrees in `$(git rev-parse --git-common-dir)/drivelink-validate/passes.json` (keyed by check name and input fingerprint, with atomic writes and file locking on `passes.lock`). Matching passes from any worktree report as `reused` with the originating worktree and revision in `execution.source` (and `[from <worktree> @ <sha7>]` in the console summary when reused from another worktree); log paths are verified by SHA-256 before being claimed. If a downstream consumer check (`apt-repo`, `ros-deb-install`) is going to run, any upstream package producer (`deb`, `ros-deb`) that was reused from another worktree or has stale/missing local artifacts re-runs first so consumers never test stale packages. Corrupt cache files are ignored and healed on the next pass; `--force` still runs the check anyway.
  - Per-worktree state (`warned` flag and build directory) stays in `build/validate/state.json`. Toolchain changes are not seen: use `--force` after one.
- **Build directories and caches** stay warm between runs. The WSL builds live in `~/.cache/drivelink/<worktree>/` inside the distro (on the Linux filesystem, outside `/tmp`, which WSL loses when idle), alongside a `src` symlink to the Windows checkout so `CCACHE_BASEDIR` matches across worktrees, and share `~/.cache/drivelink/ccache` and `~/.cache/drivelink/deps-<hash>` across worktrees. Docker checks (`ros-jazzy`, `ros-deb`, `ros-deb-install`) mount persistent cache volumes for `ccache`, `FetchContent` sources and apt package archives while still running install checks in clean `ros:<distro>` containers. Delete `~/.cache/drivelink/<worktree>` when a worktree is gone.
- **ccache.** `tools/validate.py` sets `CMAKE_C_COMPILER_LAUNCHER`, `CMAKE_CXX_COMPILER_LAUNCHER`, `CCACHE_DIR`, `CCACHE_BASEDIR`, `CCACHE_NOHASHDIR=1`, `CCACHE_COMPILERCHECK=content`, and `CCACHE_MAXSIZE` (`5G` locally) for every CMake check (`native`, `host-win`, `installer`, `host-linux`, `agent`, `deb`, and native Linux `ros`) so worktrees share cached objects (`%LOCALAPPDATA%/drivelink/ccache` on Windows, `~/.cache/drivelink/ccache` in WSL/Linux). On Windows, `validate.py` looks only at `%LOCALAPPDATA%/drivelink/tools/ccache-<ver>/ccache.exe` (installed by `tools/setup_windows.py ccache`) and never uses Strawberry's `ccache` on `PATH`; on Windows IDF checks, the IDF export enables ccache. Docker checks (`ros-jazzy`, `ros-deb`, `ros-deb-install`) use `ccache` inside persistent Docker volumes. Missing `ccache` never fails a check: the run proceeds and reports `ccache: off` (`CCACHE_DISABLE=1` opts out everywhere). Cached objects replay their warnings, so the warning scan still sees them.
- **Warnings.** The scan sees only the files compiled in that run. After a run that found warnings, the next run deletes that app's build directory and compiles everything. So fix the warning; a rerun never makes it go away. CI always builds from clean.
- **Compiler crashes.** A step that fails with `internal compiler error` in its output runs once more (see "Build traps" in this guide). If it then passes, the result says `pass (after one retry of a compiler crash)`. Nothing else is retried: a failing test fails the check.
- **Missing tools.** Every check's toolchain is looked up before anything runs. A check that can't run shows as `UNAVAILABLE` and fails the run.
- **Results.** One line per check with its time. A failure prints the end of its output. The full output is `build/validate/<check>.log`, and `build/validate/summary.txt` is the text for the PR's validation section: it has the revision and says what was not run.
- **Process output.** Commands write to a temporary file that the validator tails.
  Completion follows the command's exit, so a crashed test's descendant retaining
  stdout cannot leave validation waiting forever for pipe EOF. Partial final lines
  and nonzero exit codes are retained; failed tests are not retried.
- **Agent report.** Every completed validation invocation also writes
  `build/validate/summary.json` automatically; no extra flag is needed. Read this
  first to establish verification state, then open only the relevant log.
  `--list`, argument errors and interrupted/unhandled failures do not publish a
  report; the file describes the last completed invocation. Check its timestamps
  and source before using it as evidence for current work.
- **Adding a check:** one `Check` entry in `CHECKS`, its name in the CI job that has its toolchain, and that job in `CI_JOBS` (a new job also gets the `changes` gate; see "CI"). `tools/tests` fails when `CI_JOBS` and `ci.yml` disagree.
- **Hardware.** The script never flashes a board or opens a serial port. The HIL and smoke tests above stay separate and explicit.

### Checks before a PR

**CI is the gate.** On every pull request, CI runs the path-filtered jobs whose inputs the PR touches, in their `amd64` cells. Pushes to `main`, `v*` tags and `workflow_dispatch` run every job on both architectures. Every selected CI job must pass before a merge. Local checks are for iterating: CI runs the full gate about three times faster than this PC, so a local `full` is never required.

**Run a full CI on demand.** The `ci:full` label makes a PR's CI run every job on both architectures (`validate.py --affected --full`). Adding the label restarts CI. Add it only when a full run is needed:
- a toolchain, dependency or CI image change whose jobs the path filter doesn't widen;
- a promote PR from a long-lived branch;
- a change that may behave differently on `arm64` (packages, ROS, native code with architecture-specific paths);
- when a reviewer asks.

A change under `.github/`, `tools/validate.py`, `tools/validation/` or `tools/ci.Dockerfile` already selects every job, though only in its `amd64` cells.

**Locally, while iterating:**
- Run the check closest to the change with `--only`, using the table below. CI runs the same checks.
- Before pushing, run `python tools/validate.py quick` (`gen`, `hil-unit`, `native`, `aux-native` and this OS's host check).

`gen` always runs in CI; `native` too, unless the change is only docs or guide.

| What changes | Checks to iterate with besides `gen` and `native` |
|---|---|
| ESP32-S3 firmware | `fw-s3`, `fw-nolog` |
| `firmware/platforms/stm32/` | `fw-h723` and `native` |
| `firmware/targets/stm32h723/` | `fw-h723` (and `gen` when `notices/` changes) |
| `uart_comm`, Kconfig or sdkconfig fragments, the HIL app | also `fw-s3-hil-app` |
| Definitions, generator output, `protocol/`, the wire | `fw-s3`, `fw-nolog`, `host-win` |
| `hwcaps/`, its generators, or `vendor/` | `native` (`hwcaps` tests), `aux-native` and `gen` (`vendor.py --check`, `hwcaps` generator); a change to `hwcaps/` itself also `fw-s3`, `fw-h723` and `host-win` (core, H723 and `libdrivelink` link it) |
| Host library, CLI, vdev or GUI | `host-win`; `host-linux` for Linux, serial or PTY code |
| Agent, or what it uses of the host library or wire | `agent` |
| ROS packages, or what they use of the host library | `ros` |
| Installer, `.deb`, apt, ROS or firmware packages | the check of that package |
| Guide, or text the guide includes | `guide` |
| `aux_controller/common/`, the aux link in `protocol/` | `aux-native` and `native` (DriveLink's aux link node runs against the aux common code there), `host-win` (vdev's `bus.sim` builds it; `host-aux`) and `aux-s3`; plus the `protocol/` row for `protocol/` |
| `aux_controller/targets/esp32s3/`, or the firmware HALs it uses (`motor_hal`, `rotary_encoder_hal`, `servo_hal`, `rtos_util`) | `aux-s3` and `aux-native` (the board files and pure helpers) |

- On Linux, `host-linux` takes the place of `host-win`. A check that cannot run on the PC is left to CI and named in the PR.
- **Keep `native` local** (it is in `quick`). CI runs it only on Linux, the PC with UCRT64 GCC.
- **A new or changed check, or its toolchain,** runs once locally on Windows (and in WSL for the Linux checks the PC runs). CI covers only its own runners, and the PC's setup (Windows installs, WSL) is part of the check. Nothing else needs a local `full`.
- **Run the bare-board checks** of the affected area when firmware behavior on the device changes, not for comments, docs or a new descriptor hash alone. Follow the standing approval and per-run approval conditions in the [bench rules](bench.md#hil-pin-approval), restore the configuration, and log the run. Without the board, motor or sensor the check becomes a deferred item in the [hardware checklist](../plans/hardware-checklist.md) and does not block the PR.
- **The PR says** which checks ran locally, at which commit, which are left to CI, and whether it carries `ci:full`.
- **Every selected CI job must pass before a merge** (jobs skipped by the path filter count as passing; jobs that run only on a tag aside). Rerun a failure that looks unrelated and name it in the PR, whether or not the rerun passes.

### Automated bench runs

Install pytest and pyserial for the Windows host Python and build the host
tools. Populate the untracked `bench.local.toml` using
[the inventory template](bench.example.toml). Verify the ports and unloaded
wiring before starting. For A3, COM4 provides stack evidence and the runner
uses the main board only.

    python tools/hil.py status
    python tools/hil.py affected origin/main --json
    python tools/hil.py run --suite bare-bench
    python tools/hil.py run --affected origin/main
    python tools/hil.py review RUN
    python tools/hil.py log RUN

`--suite bare` selects normal firmware. `bare-bench` adds the crash, watchdog,
stall and bench stack cases. `nightly` is a local selector that also includes
the UART HIL app. Use `--suite nightly --only test_uart_comm` for the UART
campaign alone, or `--suite bare --only test_conformance` for descriptor-driven
module conformance. `hil.py affected BASE [--worktree] [--json]` inspects and
`hil.py run --affected BASE [--worktree]` runs the suite and `-k` filter
selected from `BASE...HEAD` (plus uncommitted working-tree changes with
`--worktree`). When no HIL path changed, `run --affected` prints the reason
and exits 0 without a run folder or log row; a git error exits 3, so pass
`--suite` instead. Use `--cli PATH` for a host binary outside the default build.
Writes to the hardware log require an explicit `log RUN --write`. Run folders
are created beside the shared lock, in the primary checkout's `build/hil/`, from
any worktree; `--lock-path` moves both. The guarded app-slot flash runs in the
exported ESP-IDF Python, not the host Python.

The private workflow runs `hil.py run --suite nightly --build-host --ci-result FILE`.
`--build-host` runs `validate.py --only host-win --force` after taking the
bench lock. `--ci-result` writes JSON with `status: busy` for a live lock owner,
`status: empty` when affected selection finds no work, or `status: reported`
with the exact `report_dir` and `verdict`. A busy receipt has exit 0. Check
the receipt status before interpreting the exit code or uploading evidence.
See [scheduled bench setup](bench.md#scheduled-windows-bench).

The `hil-unit` validation check and hosted CI job are hardware-free. The
physical gate and the recovery procedure are in [bench.md](bench.md#hil-runner-and-recovery).

### JSON report (schema version 1)

- Top-level fields: `schema_version`, UTC `started_at`/`finished_at`,
  `concurrency` (`serial`/`builds`/`full`), `source`
  (`revision`: full Git SHA, `dirty`: boolean, `worktree`: resolved checkout path; revision/dirty null if unknown), `request`
  (`mode`, `only`, `skip`, `force`, `fail_fast`, `concurrency`, `max_builds`),
  `status` (`passed`/`failed`),
  `full_gate_passed`, `hardware_status` (always `not_run`), `omitted_checks`,
  and `checks` in validator order, for checks supported on the current OS.
- Each check has `name`, `status` (`passed`, `reused`, `failed`, `unavailable`,
  `not_selected`, `skipped_after_failure`), `input_fingerprint`,
  `duration_seconds`, `steps` (`[{title, kind, started_at, finished_at, duration_seconds}]`
  for steps executed in this run, including up to a failing step; `null` when no steps
  ran), absolute `log_path`, `failure_reason`, `diagnostic_excerpt`,
  `execution`, `compiler_crash_retried`, `ccache` (`"on"`, `"off"`, or `null`
  when ccache does not apply or no steps executed), and `concurrency`
  (`serial`/`builds`/`full` when executed, or `null` when not run). Inapplicable/unknown values are null;
  fingerprints are null in CI. Unavailable/unexecuted checks never point to stale logs.
- `execution` records the actual attempt's `source` (including originating `worktree`, `revision`, and `dirty`) and UTC start/end timestamps.
  A reused check retains its original execution (including across worktrees via `passes.json`); its duration is null because no
  test ran now. Old cache entries reuse as before but have null execution/retry
  provenance. Missing log files produce null paths. The top-level source always
  identifies the current invocation, not the cached execution.
- `full_gate_passed` requires `full` mode, no omitted supported checks and no
  failures/unavailable/skipped checks. A partial run can have `status: passed`
  while this field is false. Hardware and toolchain freshness are not certified;
  existing `--force` rules still apply. Reports are replaced atomically.
- Under GitHub Actions (`GITHUB_ACTIONS` with `GITHUB_STEP_SUMMARY` set),
  `validate.py` also appends a Markdown table of selected checks and per-step
  timings to `$GITHUB_STEP_SUMMARY`.

## Version (`VERSION`)

The root `VERSION` (semver) is the one version of the repository.
`cmake/DriveLinkVersion.cmake` gives it to every CMake project before
`project()`: the firmware and HIL app as `PROJECT_VER` (GET_INFO's
`firmware_version`; `bench_fw.py`'s `-D PROJECT_VER` wins), `protocol/`,
`libdrivelink/` and the superbuild, the GUI's About, the installer and the
`.deb` packages (with `~ubuntu<release>` appended). A build at a clean checkout of tag `v<VERSION>` uses it as is; any
other build appends `+g<sha7>`, and `.dirty` with modified tracked files (git is
read at configure time). An environment `DRIVELINK_VERSION_FULL`
(`<VERSION>[+suffix]`) wins in both: `validate.py` passes the Windows
checkout's version to the `deb` build in WSL, whose git cannot read a Windows
worktree. vdev reports `<VERSION>-vdev`. The `package.xml` files repeat it
literally. `python tools/version.py --check` (in `gen`) fails on any
mismatch, and `python tools/version.py` prints the full version.

To release, run `python tools/release.py <VERSION>` (or the VS Code task
`Release version`), or edit `VERSION` and the five `package.xml` files, merge,
then push tag `v<VERSION>` on that commit. CI runs every job on the tag; when all pass,
its `release` job checks the tag against `VERSION` and that every package
carries the plain version, and publishes a GitHub Release with
`drivelink-firmware-<version>.zip`, `DriveLink-<version>-setup.exe`, 26
`.deb` packages, and `SHA256SUMS`. The Debian packages include the CLI and
agent for Ubuntu 26.04 and 24.04, the GUI for 26.04, and the four DriveLink
ROS packages for Lyrical and Jazzy, all for amd64 and arm64. Then
`apt-publish` signs those packages into the apt
repository on GitHub Pages ([packaging/apt/README.md](../packaging/apt/README.md)).

## Linux packages (`tools/setup_linux.sh`)

The one list of Ubuntu packages, for the WSL distro and the CI containers
(26.04; the `agent` profile also on 24.04, where CI builds the packages
without the GUI). It installs only what is missing and never removes or
upgrades anything.

| Profile | Packages for | Used by |
|---|---|---|
| `base` | compilers, CMake, Ninja, `ccache`, Python 3, PyYAML, git, gpg | `gen`, `native`, `aux-native` (CI native-tests), `apt-repo` |
| `agent` | the `base` packages (the GUI-less superbuild; no Qt) | `agent` (WSL and CI), `deb` on 24.04 (CI) |
| `host` (default) | `base` plus Ubuntu's Qt 6.10 development packages, the QML modules (including Qt Quick Dialogs for the GUI's file picker) and the offscreen platform plugin | `host-linux` and `deb` on 26.04 (WSL and CI) |
| `ros` | `base` plus ROS 2 (Lyrical on 26.04, Jazzy on 24.04), with `ros-base`, `ros2-control`, `ros2-controllers`, `ament-cmake-gtest`, `xacro`, `robot-state-publisher` and `ros-dev-tools` (colcon, rosdep). The setup script adds the ROS apt source when needed and checks the key fingerprint | `ros` (WSL and CI), `ros-jazzy` (its image) |
| `ros-deb` | `base` plus Bloom, rosdep, Debian packaging tools and the ROS build dependencies (`hardware_interface`, `controller_manager_msgs`, `diagnostic_msgs`, `pluginlib`, `rclcpp_lifecycle`). Any additional Build-Depends from the generated control file are installed on demand | `ros-deb` |
| `arm` | `base` plus pinned Arm GNU Toolchain `14.3.rel1` in `/opt/arm-gnu-toolchain-14.3.rel1` (`x86_64` and `aarch64`) | `fw-h723` (`amd64`-only in CI) |
| `guide` | `python3`, `python3-yaml`, `ca-certificates` (plus Node 22 / `npm` check for the Astro 5 + Starlight guide) | `guide` (local and CI) |

```bash
wsl -d Ubuntu-26.04 -u root sh tools/setup_linux.sh host
wsl -d Ubuntu-26.04 -u root sh tools/setup_linux.sh ros    # the ros check (H4a)
```

`sh tools/setup_linux.sh --check <profile>` only reports what is missing; `host-linux`
runs it first. `.gitattributes` keeps
`*.sh` at LF, because WSL runs the scripts from the Windows checkout.

## Windows tools (`tools/setup_windows.py`)

`tools/setup_windows.py` downloads, SHA-256-verifies, and unpacks the pinned
Windows `ccache` (`%LOCALAPPDATA%/drivelink/tools/ccache-<ver>/`) and Arm GNU
Toolchain `14.3.rel1` (`%LOCALAPPDATA%/drivelink/tools/arm-gnu-toolchain-14.3.rel1/`):

```powershell
python tools/setup_windows.py ccache
python tools/setup_windows.py ccache --check
python tools/setup_windows.py arm
python tools/setup_windows.py arm --check
```

`validate.py` looks only at that pinned path and never uses a `ccache` from
`PATH` (such as Strawberry Perl's). Cached objects are shared across worktrees
in `%LOCALAPPDATA%/drivelink/ccache`.

## CI (`.github/workflows/ci.yml` and `.github/workflows/docs.yml`)

CI runs on every pull request (`opened`, `synchronize`, `reopened`, `labeled`, where `labeled` restarts CI only for `ci:full`), on pushes to `main`, on pushed release tags (`v*`), on a monthly UTC schedule (`0 3 1 * *`), and on `workflow_dispatch`. Each job provides a toolchain and calls `tools/validate.py --only <checks>`; the commands are in the script. Every job sets a job-level `timeout-minutes` of roughly 3× its measured runtime (10-minute floor; `host-windows-tests` and `host-windows-package` keep 45- and 30-minute step timeouts inside 55- and 35-minute job timeouts so diagnostic artifacts still upload on a step timeout), and appends per-step `validate.py` timings to the GitHub Actions step summary. Profiled Linux/ROS CI jobs run inside prebuilt public GHCR images (`ghcr.io/<owner>/drivelink-ci`) built from `tools/ci.Dockerfile` (`ubuntu:<release>`) and `tools/ros.Dockerfile` (`ros:<distro>`) using `tools/setup_linux.sh` ("Linux packages" below) and verify them with `sh tools/setup_linux.sh --check <profile>`, falling back to stock `ubuntu:`/`ros:` images plus `tools/setup_linux.sh <profile>` on PRs when a prebuilt tag is missing or on `v*` release tags, so `ci.yml` holds no package list.
- **Path filter, architecture selection, and prebuilt image tags (`changes`, `images-build`, `images`).** The first job, `changes`, runs `tools/validate.py --affected` and `tools/validate.py --ci-images`, emitting the selected `jobs`, `arches`, dynamic `matrices` for `linux-package`, `linux-install`, `ros-deb`, and `apt-install`, and content-hashed GHCR image refs (`<profile>-<base>-<hash>`, where `<hash>` covers the monthly UTC `YYYY-MM` epoch, `tools/setup_linux.sh`, and the relevant Dockerfile):
  - On a pull request (`--affected <base sha>`), each job runs only when the PR's commits touch one of its checks' scoped inputs (the fingerprint pathspecs), its own `inputs` in `CI_JOBS` (such as the smoke scripts in `linux-install`), or a running job needs it. A plans-only PR runs only `changes`, and a docs-only PR adds `native-tests` (for `gen`). Skipped jobs count as passing.
  - Pull requests run `amd64` matrix cells by default. Adding the `ci:full` label passes `--full`, which selects every job on both architectures, on demand (see [Checks before a PR](#checks-before-a-pr)).
  - Pushes to `main`, `v*` tags, `workflow_dispatch`, schedules, any change under `.github/`, `tools/validate.py`, or `tools/ci.Dockerfile`, or a git error (with a warning) select every job; pushes to `main`, tags, `workflow_dispatch`, schedules, and git errors also select both `amd64` and `arm64`.
  - When any needed image tag or architecture is missing on GHCR during a non-tag `push`, `workflow_dispatch`, or `schedule` run (e.g. a change to `tools/setup_linux.sh` or a new monthly UTC epoch; GHCR lookup errors fail `changes` instead of rebuilding), `images-build` builds the missing per-architecture images natively on `ubuntu-latest` (`amd64`) and `ubuntu-24.04-arm` (`arm64`) and refuses to overwrite any existing GHCR tag, and `images` publishes the final manifest tags before downstream profiled jobs run. Pull requests never push to GHCR (`images-build` and `images` are skipped): if a PR's selected architecture is missing on GHCR (including fork PRs or `setup_linux.sh` edits), `changes` emits the stock `ubuntu:`/`ros:` image and the job installs packages via `tools/setup_linux.sh <profile>`. `v*` tag builds always pass `--stock` and install directly on stock `ubuntu:`/`ros:` images so releases never depend on mutable GHCR tags. When all needed GHCR tags already exist, `images-build` and `images` are skipped.
  - `linux-install`, `apt-install`, `release`, `apt-publish`, and `guide-deploy` keep stock images/runners so clean-system install checks remain authentic; `firmware`, `aux-s3`, and `firmware-package` keep `espressif/idf:v5.5.2`; `guide-preview` stays on stock `ubuntu-24.04` (where `setup_linux.sh guide` takes <1 s with Node cached, faster than a container pull).
  - Locally, `python tools/validate.py --affected origin/main` prints the same selection for the current branch's commits (`--full` shows the `ci:full` selection), and `python tools/validate.py --ci-images` prints the image refs.
- **Compiler and FetchContent caches (`.github/actions/ccache`).** Every compiling CI job (`host-windows-tests`, `host-windows-package`, `host-linux-tests`, `agent`, `ros`, `linux-package`, `ros-deb`, `firmware`, `aux-s3`, `firmware-package`, `native-tests`) restores `ccache` via `.github/actions/ccache` (pinned Windows `ccache` through `tools/setup_windows.py ccache`, `ccache` from `tools/setup_linux.sh` on Linux/ROS, and `IDF_CCACHE_ENABLE=1` on IDF containers), exports `CCACHE_DIR`, `CCACHE_BASEDIR`, `CCACHE_NOHASHDIR=1`, `CCACHE_COMPILERCHECK=content`, and a per-job `CCACHE_MAXSIZE` (400–600 M under the 10 GB repository cache budget), and appends `ccache -s` to `$GITHUB_STEP_SUMMARY`. Cache keys stay separate per job, OS, architecture, and toolchain/config (including Debug vs Release). The seven FetchContent jobs (`host-windows-tests`, `host-windows-package`, `host-linux-tests`, `agent`, `ros`, `linux-package`, `ros-deb`) also restore `DRIVELINK_DEPS_CACHE`, keyed by `tools/validate.py --deps-key` from the `changes` job. Cache saving (`actions/cache/save@v4`) runs only on pushes to `main`; PRs only restore, and `v*` tag builds set `CCACHE_DISABLE=1`, skip compiler/`FetchContent` caches, and use stock Linux/ROS images so release builds compile from clean (while retaining the pinned `windows-qt` kit cache and `setup-node` npm cache).
- `firmware` runs `fw-nolog` and `fw-s3-hil-app` in the `espressif/idf:v5.5.2` container; `aux-s3` (both S3 aux boards) runs in its own job in the same container; `firmware-package` runs `fw-s3-package` in the same container as the zero-warning main firmware build (git marked safe, so the version has its `+g<sha7>`) and uploads `drivelink-firmware`. (`fw-s3` remains in `tools/validate.py` for local iteration.)
- `fw-h723` runs `fw-h723` in the prebuilt `amd64`-only `arm` container (`ubuntu:26.04` + `tools/setup_linux.sh arm`, verified via `--check arm`).
- `release` runs only on a pushed `v*` tag, after every other job (including `ros`, `aux-s3` and `fw-h723`) passed; it
  and `apt-publish` are the only jobs with `contents: write` (see "Version" for what it checks and
  publishes).
- `gen`, `native` and `aux-native` in the prebuilt `base` container (`ubuntu:26.04` + `tools/setup_linux.sh base`, verified via `--check base`).
- Host tests and host packages are separate jobs, so a test failure never hides
  the package's result and each job finishes sooner.
- `host-linux-tests` runs `host-linux` in the prebuilt `host` container (`ubuntu:26.04` + `tools/setup_linux.sh host` with Ubuntu's Qt 6.10, the GUI's API floor, verified via `--check host`). It also covers the installed CMake packages and the Linux PTY serial path. Both host checks run CLI golden/replay and device-model CTest cases; Linux additionally checks SIGINT during testgen START. The installed consumer uses typed model headers with JSON package discovery disabled.
- `host-linux-tests` renders the guide’s scenario list against vdev and
  uploads `guide-screenshots`. `guide-preview` runs on stock `ubuntu-24.04` (faster than pulling a container since `setup_linux.sh guide` takes <1 s), installs Node 22 + `npm ci`,
  runs `validate.py --only guide`, builds the Astro guide with CI-built
  firmware and screenshots, combines it with the test-signed apt tree, and
  uploads `guide-preview`. Tag builds sign and deploy the combined release via
  `apt-publish` and `guide-deploy`.
- `.github/workflows/docs.yml` runs on pushes to `main`, pull requests touching
  guide/protocol/version files, and `workflow_dispatch`. It installs Node 22
  (cached on `guide/package-lock.json`), checks out `gh-pages` (when present),
  runs `tools/guide.py prepare --from-published build/gh-pages` (reusing the
  published light/dark GUI screenshots and Web Flasher firmware), `npm ci`,
  `npm run build`, and `tools/guide.py check`. On non-PR events it combines the
  freshly built site with any existing `dists/`, `pool/`, and
  `drivelink-archive-keyring.asc` via `tools/guide.py combine` (verified with
  `tools/apt_repo.py verify`), and deploys to GitHub Pages without disturbing
  the signed apt repository.
- `agent` runs `agent` in the prebuilt `agent` container (`ubuntu:26.04` + `tools/setup_linux.sh agent`, no Qt, verified via `--check agent`), and uploads `agent-validation` on failure. `host-linux-tests` skips the `agent` ctest label, so each test runs once.
- `ros` runs `ros` in the prebuilt `ros` containers for `lyrical` and `jazzy` (a matrix, verified via `--check ros`), and uploads `ros-<distro>-validation`.
- `linux-package` runs `deb` in a matrix of prebuilt `host` (`ubuntu:26.04`) and `agent` (`ubuntu:24.04`)
  containers driven by `needs.changes.outputs.run` (`ubuntu-latest` for `amd64`
  on PRs, plus `ubuntu-24.04-arm` for `arm64` on pushes, tags, `workflow_dispatch`,
  and `ci:full` PRs), verified via `--check host` on 26.04 and `--check agent` on 24.04.
  Git is marked safe, so the version has its `+g<sha7>`. The 24.04 build also
  holds the GCC 13 floor on Linux. Each run uploads
  `drivelink-debs-<release>-<arch>`: the CLI and agent packages, plus the GUI
  on 26.04.
- `linux-install` takes each built `linux-package` artifact into a clean
  container of its release and architecture with only git and Python. There it
  runs `installed_packages_smoke.py`:
  - install, then an upgrade from a relabelled lower version, during which
    the service is never restarted;
  - remove, reinstall and purge;
  - `systemd-analyze verify` and `udevadm verify`;
  - on 26.04, the upgrade from H2g's single `drivelink` package.

  On 26.04 it also runs `installed_gui_smoke.py --deb --vdev`: the installed
  GUI renders every screen against the installed vdev, and the screenshots
  are uploaded as `drivelink-installed-screens-<arch>`.
- `ros-deb` builds and uploads five Bloom packages for each selected
  combination of ROS distro and architecture (`amd64` on PRs; `amd64` and
  `arm64` on pushes, tags, `workflow_dispatch`, and `ci:full` PRs).
- `apt-repo` waits for `linux-package` and `ros-deb`. It passes
  `DRIVELINK_APT_ARCHES` from `changes` to `apt_repo.py build --complete` so
  PRs verify the 13 `amd64` packages while pushes, tags, `workflow_dispatch`,
  and `ci:full` PRs verify the full 26-package inventory, and uploads the
  throwaway-signed repository as `apt-repo-test`.
- `apt-install` uses that repository in clean ROS containers for the selected
  architectures. `host/test/apt_repo_smoke.py --ros` verifies install and
  purge, confirms the GUI resolves on 26.04 and a copy signed by another key
  is refused, and runs the packaged launch against the installed agent and
  vdev. `release` waits for it.
- `apt-publish` runs only on a `v*` tag, after `release`, in the environment
  `apt-repo` that holds the signing key (`APT_SIGNING_KEY`; only `v*` tags
  may deploy to it, so no other job can read the key). It signs, checks the
  key against `packaging/apt/FINGERPRINT`, verifies with the committed public
  key and force-pushes one commit to `gh-pages`.
- `host-windows-tests` and `host-windows-package` run on `windows-2025` with
  Python 3.12. Both use `.github/actions/windows-qt`, which caches Qt 6.12.0
  `win64_mingw`, Qt's MinGW 13.1.0, CMake and Ninja under `C:/Qt` and verifies
  the SDK version. The tests job runs `host-win` (45-minute limit); the package
  job installs Inno Setup 6.7.1 with Chocolatey when the runner lacks it, runs
  `installer` (30-minute limit) and uploads the setup exe as the
  `drivelink-windows-installer` artifact. The validator and preset enforce the
  selected compiler; the runner's default compiler cannot replace it. Validation
  logs and JSON/text summaries are uploaded even on failure or timeout.
- The Windows installer uses aqtinstall pinned to upstream commit
  `5a49f2b391ae8ee1d3c0dd87f8b33c1d49a4deb7`: released 3.3.0 does not handle
  the split Windows Qt 6.11+ repositories. The workflow names the exact Qt
  version and `tools_mingw1310` variant; aqt verifies the downloaded archives.
  CMake and Ninja are Qt tool variants. Bump the cache key when changing the kit
  or installation recipe; no fallback cache may supply a different kit.

## Host concurrency and time checks

### GUI shell checks (H2a-2)

Both host checks include `gui-backend` (C++/Qt model and real-vdev lifecycle,
arm/DISARM/ack, uncertain outcomes and key/popup/scrim flows) and
`gui-screenshots` (Connect/Device at both sizes/themes), alongside the
existing `gui-quick` and `gui-gallery`. Linux additionally checks an in-place
Boot over the vdev PTY. They use offscreen/software rendering and the same
CTest targets in CI; no new validator check/toolchain is needed.
The backend's QtTest function watchdog is 60 seconds, below CTest's 180-second
suite limit, so Qt can report a blocked function before the outer timeout.
The safe-mode/link-loss test records its teardown/reconnect stages in failure logs.

Later steps add `gui-monitor`, `gui-tune`, `gui-panels` (H2f: custom
panels on vdev), `gui-settings` and `gui-remote` (H3b-1: the remote rules on
both OSes; on Linux also through `drivelink-agent` and vdev, so `host-linux`
runs the remote integration) to the same CTest run.

From `host/superbuild`, run `ctest --preset windows-mingw -R '^gui-'`
(or `linux`). The complete post-review vdev campaign and fourteen-scenario render
command are in [host/gui/README.md](../host/gui/README.md#shell-screenshots).
It can repeat the backend tests and writes 56 dimension-checked PNGs.
The bare-board GUI check is `gui_backend_tests benchBoard` with
`DRIVELINK_GUI_BENCH_ENDPOINT=serial://COM3` (see the GUI README). All
scenario provisioning and fault injection use fresh temporary vdev state.
The GUI app's direct `--endpoint ... --out DIR` mode uses the supplied device
without scenario injection. Native arming fixtures save slower loop rates
and watchdog settings so they survive a simulated reboot.

### Library checks

H1c adds `host-identity` to both host checks: CLI Unicode/byte limits,
SAVE/reboot/REVERT, immutable device id and armed rename with a mock actuator
through `async_probe`. Run the same workflow on the bare board with
`python host/test/identity_smoke.py --cli <cli> --endpoint serial://COM3 --probe <async_probe>`.
The script requires clean saved settings and idle groups and restores them.

The host checks include `host-concurrency` and a separate real-vdev `host-async`
consumer alongside unit, model, golden/replay, integration and install tests.
Concurrency coverage includes single and batched typed admission racing close;
transport cancellation runs outside operation-owner locks to avoid an I/O-join
lock cycle. This is stress coverage, not a forced scheduling interleaving.
`host/test/async_probe` takes one endpoint; on a bare loops-only serial device
it also checks Boot invalidation/reload, restoring the original idle groups.
See host/README.md for its preconditions and native scheduling distinction.

`host-link` runs the link trial and the baud auto-detection of `libdrivelink`
(`link_probe`) against vdev: over TCP, and on Linux also over a PTY, where vdev drops
the traffic of every other rate and of moved wires. `link_probe` also drives the
[link-trial bench procedure](bench.md#link-trial).

For a focused Linux GNU ThreadSanitizer run, use a separate build directory:

```sh
cmake -S host/superbuild -B ~/.cache/drivelink/tsan -G Ninja -DDRIVELINK_TSAN=ON
cmake --build ~/.cache/drivelink/tsan --target host_concurrency_tests host_tests --parallel
TSAN_OPTIONS=halt_on_error=1 ~/.cache/drivelink/tsan/test/host_concurrency_tests
TSAN_OPTIONS=halt_on_error=1 ~/.cache/drivelink/tsan/test/host_tests --test-case='*model*,*snapshot*'
```

This instruments the host library and selected concurrency/model cases; it is
not a firmware sanitizer campaign. Normal host checks retain their regular
toolchains. Run builds/tests one at a time, including this optional run.
`time_smoke.py` checks the production mapped-time fields as well as the existing
held-out residual/drift gates; run idle and `--traffic` for the CH343.

## Guarded bench builds

Use `python tools/bench_fw.py <mode>` rather than editing the normal sdkconfig.
The helper exports IDF; flashing modes default to COM3 (`--port` overrides it).
Read the [bench ports and traps](bench.md) and check the [board state](../plans/hardware-checklist.md#board-state) before a run.
`--dry-run` after a subcommand prints its commands without exporting IDF,
building or flashing. Logs are in `build/bench_fw/<mode>.log`.

| Mode | Purpose |
|---|---|
| `bench` | Builds and flashes `sdkconfig.bench` in isolated `firmware/targets/esp32s3/build_bench/`; enables BenchCrash and BenchStall. |
| `normal` | Reconfigures/builds normal firmware and refuses to flash if bench or any XiP/code/rodata relocation option is enabled. |
| `xip` | Builds/flashes `sdkconfig.xip` in `firmware/targets/esp32s3/build_xip/`; verifies bench off and XiP, instruction fetch and rodata relocation on. |
| `debug` | Builds and flashes `sdkconfig.debug` in isolated `firmware/targets/esp32s3/build_debug/` for [JTAG debugging](#jtag-debugging-toolsjtagpy): both hardware watchpoints free, heap poisoning and a compiler stack guard on. |
| `ota-image` | Builds a distinct candidate in `firmware/targets/esp32s3/build_ota/`, verifies normal bench/XiP settings, and never flashes. Upload `firmware/targets/esp32s3/build_ota/drivelink_v2.bin` through the CLI OTA workflow. |
| `h723` | Builds `firmware/targets/stm32h723/` (`--no-build` skips) and flashes `drivelink_h723_loader.bin` / `drivelink_h723_app.bin` over ROM USB DFU (`USB1` default) using addresses from `memory_map.json` under a separate `bench-h723.lock` (`--loader-only`, `--app-only`, `--erase` target sectors, `--erase-all`, `--start`/`--no-start`, `--read-option-bytes`). |

All modes verify rollback, the custom dual-slot partition layout and 16 MB
flash. NVS stays at 0x9000/0x6000. Never erase flash as an update step.
Always restore `normal` after bench/XiP/debug checks and verify the board refuses
bench commands. XiP measurements are in
[the F7b record](../plans/archive/f7b-implementation.md).
OTA commands and recovery are in [host/README.md](../host/README.md#ota-f9)
and [the OTA spec](protocol/ota.md).

## JTAG debugging (`tools/jtag.py`)

OpenOCD and GDB over the ESP32-S3's built-in USB-JTAG: the native USB cable that
also carries the console. The protocol UART stays free. Read the rules and traps
in [bench.md](bench.md#jtag) first. Setup, once:

- OpenOCD, GDB and the ROM ELFs come with ESP-IDF's `install.ps1 esp32s3`; the
  tool exports ESP-IDF itself.
- On Windows the interface "USB JTAG/serial debug unit (Interface 2)" needs the
  WinUSB driver (Espressif's `idf-driver`, or Zadig). Interface 0, the COM port,
  keeps its serial driver.

```powershell
python tools/jtag.py info
python tools/jtag.py tasks
python tools/jtag.py break core::Loop::applyStaged --count 3 --dump xTickCount
```

| Command | Purpose |
|---|---|
| `info` | The running firmware and the ELF that matches it. |
| `bt`, `tasks` | Every task's backtrace; or priority, core, smallest free stack and position. |
| `print EXPR...` | GDB expressions. An assignment or a function call changes the board. |
| `break LOC`, `watch EXPR` | Stop, dump backtrace, arguments and locals, run on. `--count` stops, `--timeout` seconds, `--dump EXPR` extra values. |
| `server`, `stop` | Keep OpenOCD running for GDB or VS Code (GDB port 23333); end it. |
| `gdb` | Interactive GDB, on a running server or its own. |
| `decode [FILE]` | Source lines for a panic copied from the console. Needs no board. |

- **The ELF must match.** The tool reads the ELF SHA-256 from the running app and
  searches `firmware/targets/esp32s3/build*` and the older `firmware/build*`
  in every worktree. No match is refused (exit 2);
  `--elf FILE --allow-mismatch` overrides. `decode` does the same with the
  full SHA-256 in a `drivelink-cli --json crash-record` response or the SHA
  prefix in a panic log. A released image has no local ELF: build and flash it.
- **Normal or debug build.** Debug the normal firmware by default. It is `-Og` with
  symbols. Its stack watchpoint uses one of the two hardware watchpoints. `bench_fw.py
  debug` frees it and adds heap and stack checks.
- **Hardware breakpoints only**, two per core: a session never writes flash.
- **Every session ends with the board running**, also after an error, a timeout,
  Ctrl+C or a killed OpenOCD. The log is `build/jtag/openocd.log`.
- **VS Code** (C/C++ extension): "JTAG: start server and attach" starts the
  server, attaches and stops the server afterwards. "JTAG: attach to a running
  server" uses one you started. The committed `.vscode/launch.json` names the GDB
  of a default ESP-IDF 5.5.2 install. The ESP-IDF extension's own debugger
  bypasses the ELF check and `tools/jtag/openocd.cfg`; don't use it.
- `validate.py` never runs the tool; `gen` runs its tests.

## Serial adapter in WSL (`tools/wsl_serial.py`)

`drivelink-agent` is Linux only, so hardware tests lend the board's CH343
(1a86:55d3) to WSL through usbipd-win. Once, in an admin shell, run
`usbipd bind --busid <id>` (`python tools/wsl_serial.py status` shows the id),
and once in WSL add your user to `dialout` (`sudo usermod -aG dialout $USER`;
without it the tty refuses to open: "Permission denied"). The tool never
binds and needs no admin. Never part of `validate.py`.

| Subcommand | Purpose |
|---|---|
| `status [--json]` | Matching adapters: busid, state (not connected, not shared, shared on Windows, attached to WSL) and the WSL tty. Exit 3 if none is plugged in. |
| `attach` | Refuses (exit 2) when the adapter is missing, ambiguous without `--busid`, or not bound; else attaches and prints the Linux tty. |
| `detach` | Detaches and waits until Windows has it back; a no-op when it is not attached. |
| `run [--] CMD...` | Attaches, runs `CMD` with `DRIVELINK_WSL_TTY` set (passed into `wsl.exe` through `WSLENV`), then always detaches, also on Ctrl+C or when `CMD` fails. Returns `CMD`'s exit code, or 4 if the detach failed. |

Options (before `CMD`): `--busid`, `--vid-pid`, `--distro`, `--timeout`,
`--usbipd`, and `--dry-run`, which prints the commands that would change
anything and runs none. Give the board back with `detach` before flashing or
using the host on Windows.

## Loop-affinity checks

Bench builds record initial and first pinned post-callback affinity/CPU in
fixed internal storage. Main prints `Bench affinity` snapshots (-1 means no
affinity); loops never log them. Normal builds omit this observation.

`smoke_safety_firmware.py --any-core` checks automatic initial placement and
restores original placement. `host/test/loop_affinity_smoke.py --cli <cli>
--endpoint serial://COM3 --console COM4` checks discovered choices, Any-core
default, pending edits, persistence, ticking mocks and stacks above 1 KiB, then
restores a clean loops-only layout. Add `--bench` to require initial no-affinity
and post-tick FPU pinning; restore normal afterward. Close console before cleanup
reboots. Without console options the workflow runs on vdev in host integration.
Native loop tests cover requested affinity, saved 0/1 values, missing params,
invalid choices, DISCARD/REVERT and safe-mode edits.
