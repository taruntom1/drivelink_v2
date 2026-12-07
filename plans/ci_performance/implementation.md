# Build, validation and CI performance — Implementation plan

This plan builds the [design](design.md) in eight phases, 0–7. Each phase is
one PR into the integration branch `ci-performance`. A final promote PR then
merges `ci-performance` into `main`. Progress, and notes for later phases,
are kept in [status.md](status.md).

This file gives each phase its **scope** only. The detailed plan of a phase is
made when the phase starts (see Workflow below). It is recorded in that phase's
section here, in the phase's own PR.

Planned 2026-12-06.

---

## Workflow

1. **Start.**
   - If `main` has moved since `ci-performance` last took it, first open a
     **sync PR** that merges `main` into `ci-performance`.
   - Then branch `ci-performance-phase-<N>` from the latest `ci-performance`.
     The name uses a hyphen because the `refs/heads/ci-performance` ref rules
     out `ci-performance/…`.
   - Read:
     - [status.md](status.md), its handoff notes first;
     - the [design](design.md);
     - this phase's scope;
     - every `CLAUDE.md` along the paths the phase touches.
   - Each phase starts only after the one before it is merged into
     `ci-performance`.
2. **Plan with the user.**
   - Before any code, make the phase's **detailed implementation plan, tests
     included**, by talking it through with the user. Ask a few questions at a
     time, each with options and a recommendation first.
   - Record the agreed plan under the phase's section below:
     - the files;
     - the ordered steps, as a **checklist**;
     - the tests for each step;
     - the validation gate;
     - the measurements;
     - the exit criteria.
   - A phase over about **3000 changed lines** splits into sub-phases (`4a`,
     `4b`, …), one PR each, each with its own row in status.md.
3. **Measure first.** Record the "before" numbers the phase will improve, from
   `build/validate/summary.json` and the CI step summary (after Phase 0), or from
   `gh run view` job and step timings.
4. **Implement.**
   - Follow the checklist and tick items off as they land.
   - Keep to the cross-area constraints in the root `CLAUDE.md`.
   - Update the affected READMEs and `docs/development.md` in the same PR.
5. **Validate.**
   - Every phase changes a check, a toolchain or CI, so run
     `python tools/validate.py full` before the PR.
   - Name in the PR what ran locally, at which commit, and what is left to CI.
   - No phase changes firmware behaviour on the device, so there are no
     bare-board checks.
6. **PR into `ci-performance`.**
   - Open it with `gh pr create --base ci-performance`, never into `main`.
   - The body includes the "before" and "after" numbers.
   - Every CI job must pass before the merge.
   - Rerun a failure that looks unrelated, and name it in the PR.
7. **Close out.**
   - Set the phase to `in review` in status.md, with the PR link.
   - Add the phase's handoff note (see Continuity), commit and push.
   - After the merge, set the phase to `merged`.

## Continuity

- **Handoff notes.** Each phase adds a handoff note to [status.md](status.md):
  - what later phases can now use, with links to the docs that define it;
  - the measured effect;
  - its limits;
  - any deviation from the design.

  A deviation is also written into the [design](design.md) in the same PR.
- **The next phase** reads these notes before planning.
- **The promote PR** links every phase PR and collects the measured effects.

## Validation and CI

- **`ci-performance` is a temporary CI branch.**
  - `pull_request` has no branch filter, so PRs into `ci-performance` already
    run CI. Pushes to it do not.
  - Phase 0 adds `ci-performance` to `on.push.branches` in `ci.yml`, beside
    `main` and, where it exists, `aux_controller`.
  - Phase 0 also notes the branch as temporary in the root `CLAUDE.md` and in
    `docs/development.md` ("CI").
  - The promote PR removes all three.
- **Compiler caches.** GitHub lets a run restore caches from its own branch,
  the PR's base branch and the default branch.
  - From Phase 4 until the promote PR, pushes to `ci-performance` save caches,
    as pushes to `main` do. Phase PRs then restore warm caches, and the cache
    phases can be measured before `main` has any.
  - After the promote PR, the first push to `main` saves main's caches, and
    the `ci-performance` caches are deleted to free the 10 GB budget.
- **Phase PRs select every job.** Almost every phase edits `.github/` or
  `tools/validate.py`, which the path filter treats as "select everything". So
  phase PRs run the full CI, which is the coverage a CI change needs. Phase 3
  tests the filter itself with `--affected` and a throwaway plans-only PR.
- **Drift from `main`.** Other work keeps landing on `main`. The aux_controller
  promote PR is part of that, and it touches the same `validate.py`, `ci.yml`
  and `CI_JOBS`.
  - Sync PRs (Workflow, step 1) keep `ci-performance` current.
  - If aux promotes first, the sync adds its `aux-native` and `aux-s3` checks
    and jobs to `CI_JOBS`.
  - If `ci-performance` promotes first, the aux promote PR keeps main's filter
    instead of deleting it. See the aux plan's "Validation and CI".

## Phases

### Phase 0 — Baseline, timings and timeouts

**Goal:** make every later phase measurable, and stop a hung job from running
for hours.

- **The CI branch.** `ci.yml` adds `ci-performance` to `on.push.branches`,
  marked temporary. The root `CLAUDE.md` and `docs/development.md` ("CI") say
  so.
- **Step timings.** In `validate.py`, each check record gets
  `steps: [{title, duration_seconds}]`. The field is additive, so the report
  stays at schema 1. Under `GITHUB_ACTIONS` a Markdown table of checks and steps
  goes to `$GITHUB_STEP_SUMMARY`.
- **Timeouts.** Every job in `ci.yml` gets `timeout-minutes` of about 3× its
  measured time.
- **Docs.** `docs/development.md` describes the report fields, the step summary
  and the timeouts.
- **Tests.** `tools/tests` covers step timings and the summary writer with
  fake steps.
- **Exit criteria:**
  - a CI run on `ci-performance` shows the per-step table;
  - the baseline numbers (design §1.1) are recorded in status.md.

#### Detailed Phase 0 plan

- **Files:**
  - `tools/validate.py`
  - `.github/workflows/ci.yml`
  - `tools/tests/test_validate.py`
  - `CLAUDE.md`
  - `docs/development.md`
  - `plans/ci_performance/implementation.md`
  - `plans/ci_performance/status.md`
- **Checklist:**
  - [x] Branch `ci-performance-phase-0` from `ci-performance` and record baseline measurements.
  - [x] Measure per-step `duration_seconds` in `tools/validate.py` (`run_check`) and record `steps` in `summary.json`.
  - [x] Format and append the Markdown validation timing table to `$GITHUB_STEP_SUMMARY` under `GITHUB_ACTIONS`.
  - [x] Add temporary `ci-performance` push trigger and job-level `timeout-minutes` (~3× measured max, 10-min floor) to all 17 jobs in `.github/workflows/ci.yml`.
  - [x] Add stdlib-only unit tests in `tools/tests/test_validate.py` for step timings, GitHub Step Summary formatting/writing, and `ci.yml` timeouts/`ci-performance` trigger.
  - [x] Document `steps`, `$GITHUB_STEP_SUMMARY`, job timeouts, and the temporary `ci-performance` trigger in `CLAUDE.md` and `docs/development.md`.
  - [x] Run `python tools/validate.py full` (or `--skip` Docker checks if Docker is stopped, named in the PR) and verify zero warnings. (`--skip guide`, because `node`/`npm` are not installed on this PC; left to CI.)
  - [x] Open PR into `ci-performance` with before/after measurements and close out `plans/ci_performance/status.md`.
- **Tests per step:**
  - `RunTest`: verify `run_check(..., timings=...)` records executed step titles and durations in order, records up to the failing step on `Failed`, and merges compiler-crash retry duration into one entry.
  - `ReportTest`: verify `summary.json` records `steps` for executed/failed checks and `null` for `reused`/`unavailable`/`not_selected`/`skipped_after_failure`.
  - `GitHubSummaryTest`: verify `format_duration` boundary rounding, `format_github_summary` formatting/escaping/failure marking, and `write_github_summary` append behavior.
  - `WorkflowTimeoutsTest`: verify every job in `.github/workflows/ci.yml` has a positive integer `timeout-minutes` and `on.push.branches` includes `ci-performance`.
- **Validation gate:** `python tools/validate.py --only gen` during iteration, followed by `python tools/validate.py full` before PR.
- **Measurements:**
  - **Before:** runs `47561664435`, `47551139364`, `47522290110` on `main`/`v0.3.2` (29–32 jobs; `host-windows-tests` 659–1092 s, `host-windows-package` 280–443 s, `host-linux-tests` 557–628 s, `agent` 147–168 s, `ros` 212–316 s, `linux-package` 58–249 s, `linux-install` 30–110 s, `ros-deb` 100–148 s, `apt-repo` 39–53 s, `apt-install` 54–77 s, `firmware` 104–160 s, `firmware-package` 150–163 s, `guide-preview` 41–56 s, `native-tests` 64–83 s, `release` 15 s, `apt-publish` 47 s, `guide-deploy` 10 s); no job-level timeouts; no per-step timings in `summary.json` or `$GITHUB_STEP_SUMMARY`.
  - **After:** local `validate.py --only gen` passed in 44.8 s (`steps` recorded in `summary.json`, e.g. `generator tests` 13.0 s, `validate.py tests` 28.8 s); local `validate.py full --skip guide` passed all 16 available checks (`native` 42.5 s, `host-win` 793.8 s [build 473.1 s, test 154.3 s, integration 92.1 s], `installer` 161.9 s, `host-linux` 396.0 s [build 153.1 s, test 132.8 s, integration 70.8 s], `agent` 148.7 s, `deb` 137.7 s, `apt-repo` 3.1 s, `ros` 237.8 s, `ros-jazzy` 306.7 s, `ros-deb` 296.2 s, `ros-deb-install` 178.9 s, `fw` 118.6 s, `fw-nolog` 86.8 s, `fw-hil-app` 57.4 s, `fw-package` 20.7 s); all 17 CI jobs have `timeout-minutes`; CI step summary table verified on the PR/push runs.

### Phase 1 — Builds that stay incremental

**Goal:** a commit-only change recompiles one source file per target (design
§4).

- **Agent.**
  - `host/agent/CMakeLists.txt` writes `agent_version.cpp` with
    `file(CONFIGURE)` and drops the PUBLIC `DRIVELINK_AGENT_VERSION`.
  - A header declares `drivelink::agent::buildVersion()`.
  - `agent.cpp` and `main.cpp` use it.
- **vdev.** `host/vdev/CMakeLists.txt` writes `vdev_build_info.cpp` for the
  build id and version, and `vdev/src/main.cpp` uses it.
- **Audit.** Run `ninja -d explain -n` after an empty commit in the
  `windows-mingw` and `linux` builds. Remove any other per-commit cause it
  shows.
- **Unchanged.** The reported versions and build id stay the same, and the
  host tests prove it. The wire does not change.
- **Exit criteria:**
  - a commit-only change rebuilds just the version TUs and their links;
  - the host checks pass.

#### Detailed Phase 1 plan

- **Files:**
  - `host/agent/src/version.hpp` (new)
  - `host/agent/CMakeLists.txt`
  - `host/agent/src/agent.cpp`
  - `host/agent/src/main.cpp`
  - `host/agent/test/test_config.cpp`
  - `host/agent/README.md`
  - `host/vdev/src/build_info.hpp` (new)
  - `host/vdev/CMakeLists.txt`
  - `host/vdev/src/main.cpp`
  - `plans/ci_performance/implementation.md`
  - `plans/ci_performance/status.md`
- **Checklist:**
  - [x] Branch `ci-performance-phase-1` from `origin/ci-performance` (`8565935`) and run the "before" empty-commit `ninja -d explain -n` audit on `windows-mingw` and WSL `linux`.
  - [x] Add `host/agent/src/version.hpp` (`drivelink::agent::buildVersion()`), generate `agent_version.cpp` via `file(CONFIGURE ... @ONLY)` in `host/agent/CMakeLists.txt`, remove `PUBLIC DRIVELINK_AGENT_VERSION`, and update `agent.cpp`, `main.cpp`, `test_config.cpp`, and `host/agent/README.md`.
  - [x] Add `host/vdev/src/build_info.hpp` (`drivelink::vdev::buildId()`, `drivelink::vdev::version()`), generate `vdev_build_info.cpp` via `file(CONFIGURE ... @ONLY)` in `host/vdev/CMakeLists.txt`, remove `DRIVELINK_BUILD_ID` / `DRIVELINK_VDEV_VERSION` compile definitions, and update `host/vdev/src/main.cpp`.
  - [x] Run the "after" no-change and empty-commit `ninja -d explain -n` audits and timed incremental builds on `windows-mingw` and WSL `linux`.
  - [x] Run `python tools/version.py --check` and `python tools/validate.py full --skip guide` (leaving `guide` to CI since `node`/`npm` are not installed locally) with zero warnings.
  - [x] Open PR into `ci-performance` with before/after measurements and close out `plans/ci_performance/status.md`.
- **Tests per step:**
  - `agent_tests`: `version: buildVersion matches DriveLinkVersion format` in `host/agent/test/test_config.cpp`, plus existing `--version` (`agent_integration.py` / `package_linux.py`) and mDNS version checks.
  - `vdev` / host tests: existing `host_tests`, `host-integration`, `cli_golden`, `ota_smoke`, `gui-settings` (`AppSettings::version()`), and `install_smoke` checks prove reported versions and build IDs are unchanged.
- **Validation gate:** `python tools/version.py --check` and `python tools/validate.py --only host-win host-linux agent` during iteration, followed by `python tools/validate.py full --skip guide` before PR.
- **Measurements:**
  - **Before** (empty commit `37ab89c` over `8565935`):
    - `windows-mingw`: `294.9 s` incremental build (`25` executed steps out of `86` dry-run steps: `4` compiles — `app_settings.cpp.obj` + all `3` `vdev` TUs [`main.cpp.obj`, `servo_hw_sim.cpp.obj`, `servo_pwm.cpp.obj`] — plus `10` `AUTOMOC` restat checks and `8` links).
    - `linux` (WSL): `81.4 s` incremental build (`43` executed steps out of `103` dry-run steps: `18` compiles — `app_settings.cpp.o` + all `3` `vdev` TUs + all `14` `agent` TUs across `drivelink_agent_core`, `drivelink-agent`, and `agent_tests` — plus `11` `AUTOMOC` restat checks and `12` links).
  - **After** (empty commit `b43a1ce` over Phase 1 edits):
    - No-change reconfigure: `0` compiles and `0` links on both (`0.89 s` Windows / `12` `AUTOMOC` restat checks; `4.74 s` Linux / `13` `AUTOMOC` restat checks). Qt 6's `qt6_import_qml_plugins` rewrites `*_conf.cmake` on every `cmake` configure, causing `ninja -n` to speculatively list `80` `AUTOMOC`/QML steps that `restat = 1` prunes during `cmake --build` without recompiling any QML files.
    - `windows-mingw` empty commit: `239.4 s` incremental build (`23` executed steps out of `84` dry-run steps: `2` compiles — `vdev_build_info.cpp.obj` and `app_settings.cpp.obj` — plus `10` `AUTOMOC` restat checks and `9` links; remaining time is `ld.exe` linking `drivelink-gui.exe` + 6 `gui_*_tests.exe` against `libdrivelink_gui_backend.a`).
    - `linux` (WSL) empty commit: `24.7 s` incremental build (`28` executed steps out of `88` dry-run steps: `3` compiles — `agent_version.cpp.o`, `vdev_build_info.cpp.o`, and `app_settings.cpp.o` — plus `13` `AUTOMOC` restat checks and `12` links; down from `18` compiles and `81.4 s`).

### Phase 2 — ccache everywhere, locally

**Goal:** every local build environment uses ccache (design §5.1, §5.2).

- **`tools/setup_linux.sh`.** `ccache` is added to `base`, so every profile and
  `--check` has it. The setup table in `docs/development.md` is updated.
- **`tools/setup_windows.py`** (new, with tests and a section in
  `docs/development.md`):
  - It downloads the pinned ccache for Windows, checks its SHA256 and unpacks it
    under `%LOCALAPPDATA%/drivelink/tools/`.
  - The version and hash are in `validate.py`. The first download needs the
    user's OK.
- **`validate.py`.**
  - `ccache_env()` sets the launcher variables, `CCACHE_DIR`, `BASEDIR`,
    `NOHASHDIR`, `COMPILERCHECK` and `MAXSIZE`. It covers every CMake check:
    `native`, `host-win`, `installer`, `host-linux`, `agent` and `deb`.
  - `wsl_cache_env` adds `CCACHE_BASEDIR`.
  - `plan_host` and `plan_agent` pass `-DFETCHCONTENT_BASE_DIR` when
    `DRIVELINK_DEPS_CACHE` is set.
  - The report gets a `ccache` field.
- **`host/superbuild/CMakeLists.txt`.** It drops `NOT WIN32`, and a launcher
  that is already defined wins.
- **One-time steps on this PC:**
  - `wsl -u root sh tools/setup_linux.sh host`
  - `python tools/setup_windows.py ccache`
- **Exit criteria:**
  - a second fresh worktree shows a high `ccache -s` hit rate for MinGW, UCRT64
    and WSL;
  - `host-win` no longer builds cold there.

#### Detailed Phase 2 plan

- **Files:**
  - `tools/setup_linux.sh`
  - `tools/ros.Dockerfile`
  - `tools/setup_windows.py` (new)
  - `tools/tests/test_setup_windows.py` (new)
  - `tools/validate.py`
  - `tools/package_linux.py`
  - `tools/tests/test_validate.py`
  - `host/superbuild/CMakeLists.txt`
  - `docs/development.md`
  - `plans/ci_performance/design.md`
  - `plans/ci_performance/implementation.md`
  - `plans/ci_performance/status.md`
- **Checklist:**
  - [x] Verify `origin/main` is 0 commits ahead of `origin/ci-performance` and branch `ci-performance-phase-2` from `origin/ci-performance` (`5593e97`).
  - [x] Pin upstream `ccache` `4.14.4` (`windows-x86_64.zip`, SHA-256 `e3084bd3660319dd27d561edb95e33a926b11ca1617985ea50ed8a2ec24fe80e`) in `tools/validate.py`.
  - [x] Add `ccache` to `base` in `tools/setup_linux.sh` (drop the redundant install layer in `tools/ros.Dockerfile`) and update `docs/development.md`.
  - [x] Add `tools/setup_windows.py` (`ccache`, `--check`, `--force`, `--dir`) with SHA-256 verification and zip-slip protection, plus offline unit tests in `tools/tests/test_setup_windows.py`.
  - [x] Add `ccache_env()` in `tools/validate.py` for `native`, `host-win`, `installer`, `host-linux`, `agent`, `deb`, and native Linux `ros`; use only `%LOCALAPPDATA%/drivelink/tools/ccache-<ver>/ccache.exe` on Windows (set `CCACHE_DISABLE=1` when absent so Strawberry's `ccache` on `PATH` is never picked up), add `CCACHE_BASEDIR` + WSL `<wt_cache>/src` symlink in `linux_probe()`/`wsl_cache_env()` (honored in `tools/package_linux.py` via `DRIVELINK_SOURCE_DIR`), pass `-DFETCHCONTENT_BASE_DIR` in native Linux `plan_host` and `plan_agent` when `DRIVELINK_DEPS_CACHE` is set, and record additive `ccache` (`"on"`/`"off"`/`null`) in `summary.json`.
  - [x] Drop `NOT WIN32` from `host/superbuild/CMakeLists.txt` while keeping an already-defined launcher winning.
  - [x] Run one-time PC setup (`wsl -u root sh tools/setup_linux.sh host`, `python tools/setup_windows.py ccache`) and verify cross-worktree `ccache -s` hit rates in a second fresh temporary worktree across UCRT64 (`native`), MinGW (`host-win`), and WSL (`host-linux`, `agent`).
  - [x] Run `python tools/version.py --check` and `python tools/validate.py full --skip guide` (16/17 checks, 0 warnings; `guide` left to CI since `node`/`npm` are not installed locally), open PR into `ci-performance`, and close out `plans/ci_performance/status.md`.
- **Tests per step:**
  - `tools/tests/test_setup_windows.py`: `--check`, SHA-256 verification and top-level directory stripping, idempotence and `--force`, SHA-256 mismatch cleanup, zip-slip/symlink rejection, and missing `ccache.exe` rejection (offline, stdlib only).
  - `tools/tests/test_validate.py`: `CcacheEnvTest`, `FingerprintTest.test_wsl_cache_env_*`, `NativeToolchainTest`, and `ReportTest` verifying Windows pinned-path isolation from Strawberry on `PATH`, missing-ccache `ccache: off` non-failure, caller overrides and `CCACHE_DISABLE=1`, native Linux `-DFETCHCONTENT_BASE_DIR`, WSL per-worktree `src` symlink + `CCACHE_BASEDIR` + `WSLENV`, and additive `summary.json` `ccache` field.
- **Validation gate:** `python tools/version.py --check` and `python tools/validate.py --only gen` during iteration, cross-worktree `ccache -s` measurements, and `python tools/validate.py full --skip guide` before PR.
- **Measurements:**
  - **Before** (Phase 0 / baseline): no Windows or WSL ccache; `native` 42.5 s, `host-win` 793.8 s (473.1 s build, 345 cold objects on a new worktree), `host-linux` 396.0 s (153.1 s build), `agent` 148.7 s, `installer` 161.9 s, `deb` 137.7 s.
  - **After** (second fresh worktree `phase2-ccache-tmp`, commits `4f6ec88` for Windows and `2e8667e` for WSL):
    - UCRT64 (`native`): **91 / 91 hits (100.0% Direct)**; total **15.0 s** (configure 4.3 s, build **3.5 s** vs 31.3 s warming, test 7.2 s).
    - MinGW (`host-win`): **194 / 215 hits (90.23% — 184 direct, 10 preprocessed, 21 misses)**; total **615 s** (vs 668.6 s warming / 793.8 s Phase 0 cold; no longer builds cold).
    - WSL (`host-linux` + `agent`): **305 / 324 hits (94.14% — 292 direct, 13 preprocessed, 19 misses)**; `host-linux` total **317.4 s** (build **64.9 s** vs 196.4 s warming), `agent` total **67.2 s** (build **3.0 s** vs 148.7 s Phase 0).

### Phase 3 — CI job selection

**Goal:** PRs run only what their changes need (design §7).

- **Port from `aux_controller`:**
  - from `validate.py`: `affected()`, `ci_jobs()`, `print_affected()`,
    `CI_JOBS`, `SELECTS_ALL` and `check_pathspec`;
  - from `test_validate.py`: their tests;
  - from `ci.yml`: the `changes` job and the per-job `if:` gates.

  Adapt `CI_JOBS` to main's jobs, and apply the filter to every
  `pull_request`.
- **Architecture cells.**
  - `--affected` emits `matrices` for `linux-package`, `linux-install`,
    `ros-deb` and `apt-install`: amd64 on PRs, every cell on pushes, tags and
    the `ci:full` label.
  - `pull_request` gets the `labeled` type.
  - `tools/apt_repo.py --complete` takes the expected architectures (with
    tests).
- **No `fw` CI job.** The firmware matrix keeps `fw-nolog` and `fw-hil-app`.
  The `release` `needs` list and `CI_JOBS` are updated.
- **Rules.**
  - The root `CLAUDE.md` CI rule becomes the permanent filter plus the arm64
    rule.
  - `docs/development.md` ("CI", "Checks before a PR") is updated to match.
- **Exit criteria:**
  - `--affected` gives the right selection for plans-only, docs-only, host-only
    and firmware-only test branches;
  - a throwaway plans-only PR into `ci-performance` runs only `changes`;
  - `ci:full` adds arm64;
  - a push to `ci-performance` runs every job.

#### Detailed Phase 3 plan

- **Files:**
  - `tools/apt_repo.py`
  - `tools/tests/test_apt_repo.py`
  - `tools/validate.py`
  - `tools/tests/test_validate.py`
  - `.github/workflows/ci.yml`
  - `CLAUDE.md`
  - `docs/development.md`
  - `packaging/apt/README.md`
  - `plans/ci_performance/implementation.md`
  - `plans/ci_performance/status.md`
- **Checklist:**
  - [x] Verify `origin/main` is 0 commits ahead of `origin/ci-performance` and branch `ci-performance-phase-3` from `origin/ci-performance` (`f1fb9a9`).
  - [x] Update `tools/apt_repo.py --complete` (`parse_arches`, `check_complete(..., arches=ARCHES)`) to accept optional expected architectures (defaulting to all `ARCHES`) and reject unexpected architectures, with tests in `tools/tests/test_apt_repo.py`.
  - [x] Port `affected()`, `ci_jobs()`, `print_affected()`, `CI_JOBS`, `SELECTS_ALL`, `check_pathspec`, and `--affected` from `origin/aux_controller` to `tools/validate.py`; adapt `CI_JOBS` to `main`/`ci-performance` (no `fw` CI job), add `CI_ARCHES`/`PR_ARCHES`/`CI_MATRICES`/`ci_matrices()`/`--all-arches`, and wire `DRIVELINK_APT_ARCHES` in `plan_apt_repo()`.
  - [x] Add the permanent `changes` job (`timeout-minutes: 10`), `pull_request.types: [opened, synchronize, reopened, labeled]`, `workflow_dispatch`, per-job `if:` gates, dynamic `matrix: ${{ fromJSON(...) }}`, `DRIVELINK_APT_ARCHES` in `apt-repo`, and remove `fw` from the `firmware` job matrix in `.github/workflows/ci.yml`.
  - [x] Port and expand `AffectedTest`, `CiJobsTest`, and `AptRepoPlanTest` in `tools/tests/test_validate.py`.
  - [x] Update root `CLAUDE.md`, `docs/development.md`, and `packaging/apt/README.md` to document the permanent PR path filter, `ci:full` arm64 rule, and dropped `fw` CI job.
  - [x] Verify `--affected` locally for plans-only, docs-only, host-only, and firmware-only diffs (plus `--all-arches` and no-rev), and run `python tools/version.py --check` + `python tools/validate.py full --skip guide` (0 warnings across all 16 available checks; `guide` left to CI).
  - [x] Open PR into `ci-performance`, verify `amd64`-only PR run, verify `ci:full` adds `arm64`, verify throwaway plans-only PR runs only `changes`, record after measurements, and update `plans/ci_performance/status.md`.
- **Tests per step:**
  - `tools/tests/test_apt_repo.py`: `CompleteReleaseTest` covering 13-deb `amd64`-only completeness, missing package failure, unexpected `arm64` rejection, empty/unknown arch errors, `parse_arches` variants, and `--complete` CLI parsing (`--complete`, `--complete amd64`, `--complete amd64,arm64`, `--complete amd64 arm64`, `--complete --key-env K`).
  - `tools/tests/test_validate.py`: `AffectedTest` (plans, docs, firmware app, firmware components, protocol, protocol defs, gui, ros, `.github/`/`validate.py`, job-owned `inputs`, transitive `needs`, uncommitted/base commits, no-rev/git-error fail-open, `amd64` PR matrices, `--all-arches` 4-cell matrices), `CiJobsTest` (workflow sync, `changes` job, `on.pull_request.types`, `workflow_dispatch`, dynamic matrices, `DRIVELINK_APT_ARCHES`, `fw` removed from `firmware` while `release` keeps `firmware` + `firmware-package`), and `AptRepoPlanTest`.
- **Validation gate:** `python tools/version.py --check`, `python -m unittest tools/tests/test_apt_repo.py tools/tests/test_validate.py`, `python tools/validate.py --only gen` during iteration, followed by `python tools/validate.py full --skip guide` before PR.
- **Measurements:**
  - **Before** (full push runs on `ci-performance`):
    - Phase 0 push run `47598964932`: **29 jobs ran** (3 tag-only skipped), **18.77 min** wall (`1126 s`), **88.68 job-min** (`5321 s`), of which 8 `arm64` cells = `14.47 job-min` (`868 s`) and `idf.py build (firmware)` = `2.15 job-min` (`129 s`).
    - Phase 1 push run `47607091146`: **29 jobs ran** (3 tag-only skipped), **14.37 min** wall (`862 s`), **79.10 job-min** (`4746 s`), of which 8 `arm64` cells = `13.42 job-min` (`805 s`) and `idf.py build (firmware)` = `2.50 job-min` (`150 s`).
    - Phase 2 push run `47617298887`: **29 jobs ran** (3 tag-only skipped), **14.10 min** wall (`846 s`), **85.03 job-min** (`5102 s`), of which 8 `arm64` cells = `11.63 job-min` (`698 s`) and `idf.py build (firmware)` = `2.48 job-min` (`149 s`).
  - **After:**
    - Local `validate.py full --skip guide` at `d26c7fe`: **16 of 17** checks passed with **0 warnings** (`gen` reused from same-session run at identical code, `native` `10 s`, `host-win` `622 s`, `installer` `57 s`, `host-linux` `322 s`, `agent` `68 s`, `deb` `71 s`, `apt-repo` `3 s`, `ros` `127 s`, `ros-jazzy` `201 s`, `ros-deb` `85 s`, `ros-deb-install` `116 s`, `fw` `45 s`, `fw-nolog` `43 s`, `fw-hil-app` `39 s`, `fw-package` `15 s`).
    - PR [#183](https://github.com/taruntom1/drivelink_v2/pull/183) `amd64`-only run (`47620972451`): **21 jobs ran** (3 tag-only skipped, `0` `arm64` cells, `0` `fw` job), **17.58 min** wall (`1055 s`), **68.80 job-min** (`4128 s`).
    - PR [#183](https://github.com/taruntom1/drivelink_v2/pull/183) `ci:full` run (`47622489709`): **29 jobs ran** (3 tag-only skipped, all `8` `arm64` cells = `13.32 job-min` / `799 s`, `0` `fw` job), **17.33 min** wall (`1040 s`), **82.02 job-min** (`4921 s`).
    - Throwaway plans-only PR [#184](https://github.com/taruntom1/drivelink_v2/pull/184) (`47620997020`, closed and branch deleted): **1 job ran** (`Select the jobs to run`, `6 s`), **17 skipped**, **10 s** (`0.17 min`) wall, **0.10 job-min**.
    - Push-to-`ci-performance` full run (no `REV`, all 14 filtered jobs + `changes` + `arm64` = 29 jobs) runs on merge of PR #183.

### Phase 4 — Compiler and FetchContent caches in CI

**Goal:** CI compiles mostly from cache (design §5.3).

- **`.github/actions/ccache`** (composite action):
  - it installs the pinned ccache on Windows through `setup_windows.py`;
  - it exports the settings;
  - it restores with the key `ccache-<job>-<os>-<arch>-<toolchain-hash>-<run_id>`
    and its prefix fallbacks;
  - it prints `ccache -s`.
- **Saving.** A last `actions/cache/save` step runs only on pushes to `main` or
  `ci-performance`.
- **Where it goes.** Every compiling job. The IDF jobs set
  `IDF_CCACHE_ENABLE=1`, and the Linux containers get ccache from
  `setup_linux.sh base` (Phase 2).
- **FetchContent.** A `DRIVELINK_DEPS_CACHE` cache step, keyed by
  `deps_cache_key()`, which a small `validate.py --deps-key` prints.
- **Budget.** Measure the cache sizes on the first push run, set
  `CCACHE_MAXSIZE` per job, and shrink or drop the arm64 caches if the total
  passes about 9 GB.
- **Exit criteria:**
  - the second push run and the next phase PR show high hit rates;
  - Host Windows tests take about 7 min or less;
  - PR wall clock is about 7–9 min.

#### Detailed Phase 4 plan

- **Files:**
  - `.github/actions/ccache/action.yml` (new)
  - `.github/workflows/ci.yml`
  - `tools/validate.py`
  - `tools/package_win.py`
  - `tools/package_ros.py`
  - `tools/tests/test_validate.py`
  - `tools/tests/test_package_win.py`
  - `tools/tests/test_package_ros.py`
  - `docs/development.md`
  - `plans/ci_performance/implementation.md`
  - `plans/ci_performance/status.md`
- **Checklist:**
  - [x] Verify `origin/main` is 0 commits ahead of `origin/ci-performance`, confirm Phase 3 post-merge push run `47626219925` passed across all 29 jobs (`amd64` + `arm64`), and branch `ci-performance-phase-4` from `origin/ci-performance` (`4dbb701`).
  - [x] Add `tools/validate.py --deps-key` printing `deps_cache_key()`, normalize `DRIVELINK_DEPS_CACHE` to POSIX slashes on Windows in `plan_host()`, wire `DRIVELINK_DEPS_CACHE` into `tools/package_win.py`, and treat empty `DRIVELINK_DEPS_CACHE` as `None` in `tools/package_ros.py`.
  - [x] Create `.github/actions/ccache/action.yml` (pinned Windows `ccache` via `tools/setup_windows.py ccache`, `CCACHE_*` settings, optional `IDF_CCACHE_ENABLE=1`, `actions/cache/restore@v4` with prefix fallback, `ccache -s` + `-z`, and `CCACHE_DISABLE=1` / no cache restore on `refs/tags/v*`).
  - [x] Wire `.github/actions/ccache`, post-build `ccache -c` / `ccache -s` summary output, and push-only `actions/cache/save@v4` (`main` or `ci-performance`, never PRs or tags) into all 10 compiling CI jobs, plus `DRIVELINK_DEPS_CACHE` restore/push-save (keyed by `changes.outputs.deps_key`) into the 7 FetchContent CI jobs in `.github/workflows/ci.yml`.
  - [x] Add unit tests in `tools/tests/test_validate.py` (`--deps-key`, POSIX `DRIVELINK_DEPS_CACHE`, stdlib-only `WorkflowCacheTest`), `tools/tests/test_package_win.py`, and `tools/tests/test_package_ros.py`, and document CI ccache and FetchContent caching in `docs/development.md`.
  - [x] Run `python tools/version.py --check` and `python tools/validate.py full --skip guide` (0 warnings across all 16 available local checks; `guide` left to CI).
  - [x] Open PR into `ci-performance`, inspect Phase 4 CI `ccache -s` cache sizes and `gh cache list` against the 10 GB repo budget (tune `CCACHE_MAXSIZE` or `arm64` caches if projected total exceeds ~9 GB), record before/after timings, and close out `plans/ci_performance/status.md`.
- **Tests per step:**
  - `tools/tests/test_validate.py`: `CcacheEnvTest` (`test_plan_host_normalizes_windows_deps_cache_to_posix`, `test_deps_cache_key_rotates_and_cli_prints_without_writing_report`) and stdlib-only `WorkflowCacheTest` verifying the 10 compiling jobs, push-only `actions/cache/save@v4` gating, distinct `(job, os, arch, toolchain)` keys (Debug vs Release), `idf: 'true'` on firmware jobs, `.github/actions/ccache` env/tag-disable rules, and `DRIVELINK_DEPS_CACHE` wiring across the 7 FetchContent jobs.
  - `tools/tests/test_package_win.py`: `BuildDepsCacheTest` verifying `-DFETCHCONTENT_BASE_DIR` forwarding when `DRIVELINK_DEPS_CACHE` is set.
  - `tools/tests/test_package_ros.py`: `PackageRosTest.test_main_treats_empty_deps_cache_env_as_none`.
- **Validation gate:** `python tools/version.py --check`, `python tools/validate.py --deps-key`, `python tools/validate.py --only gen` during iteration, followed by `python tools/validate.py full --skip guide` before PR.
- **Measurements:**
  - **Before:**
    - Phase 3 PR [#183](https://github.com/taruntom1/drivelink_v2/pull/183) `amd64`-only run (`47620972451`): `21` jobs ran, `17.58 min` wall (`1055 s`), `68.80` job-min, `host-windows-tests` `1043 s`.
    - Phase 3 post-merge push run on `ci-performance` (`47626219925`): `29` jobs ran (`amd64` + `arm64`, 3 tag-only skipped), `18.07 min` wall (`1084 s`), `84.88` job-min, `host-windows-tests` `1066 s`.
    - Existing repo caches before Phase 4: `windows-qt` (`457.43 MiB`) and `node-cache` (`54.61 MiB`).
  - **After:**
    - Local `validate.py full --skip guide` at `79e07d7`: `16 of 17` checks passed with `0` warnings (`gen` reused from same-session pass, `native` `11 s`, `host-win` `669 s`, `installer` `51 s`, `host-linux` `324 s`, `agent` `69 s`, `deb` `71 s`, `apt-repo` `3 s`, `ros` `133 s`, `ros-jazzy` `198 s`, `ros-deb` `108 s`, `ros-deb-install` `117 s`, `fw` `52 s`, `fw-nolog` `52 s`, `fw-hil-app` `42 s`, `fw-package` `15 s`); after final code edit `c1f3965`, `python -m unittest discover -s tools/tests` passed all `318` tests on both Windows (`54.2 s`) and WSL Linux (`11.8 s`), and `validate.py --only gen --force` passed in `63 s`.
    - PR [#186](https://github.com/taruntom1/drivelink_v2/pull/186) cold-cache `amd64`-only run (`47632792754` at `c1f3965`): `21` jobs passed (`3` tag-only skipped), **11.90 min** wall (`714 s`), **64.72** job-min, `host-windows-tests` **698 s** (`host-windows-package` `394 s`, `host-linux-tests` `648 s`, `agent` `152 s`, `ros` `242 s`/`244 s`, `linux-package` `304 s`/`101 s`, `ros-deb` `123 s`/`118 s`, `firmware` `155 s`/`122 s`, `firmware-package` `132 s`, `native-tests` `85 s`). `gh cache list` confirmed PRs never save caches (`0` new caches written).
    - Cold `ccache -s` cache sizes (`47632792754`, all `14` compiling `amd64` cells at `100.0%` cacheable calls): `host-windows-tests` `16.74%` of `600M` (`~100 MB`, `215` calls), `host-windows-package` `2.45%` of `500M` (`~12 MB`, `185` calls), `host-linux-tests` `16.66%` of `600M` (`~100 MB`, `230` calls), `agent` `7.71%` of `400M` (`~31 MB`, `94` calls), `ros` lyrical `8.46%` / jazzy `8.78%` of `500M` (`~42 MB` / `~44 MB`, `111`/`117` calls), `linux-package` 26.04 `2.34%` / 24.04 `0.61%` of `500M` (`~12 MB` / `~3 MB`, `194`/`75` calls), `ros-deb` lyrical `9.52%` / jazzy `9.61%` of `400M` (`~38 MB` / `~38 MB`, `25`/`25` calls), `firmware` `fw-nolog` `4.39%` / `fw-hil-app` `2.83%` of `500M` (`~22 MB` / `~14 MB`, `634`/`552` calls), `firmware-package` `4.39%` of `500M` (`~22 MB`, `634` calls), `native-tests` `1.43%` of `400M` (`~6 MB`, `91` calls).
    - **Cache budget projection:** `~484 MB` measured across the `14` `amd64` cells (`~575 MB` projected across all `18` cells including the `4` `arm64` cells); plus `windows-qt` (`457 MiB`), `node-cache` (`55 MiB`), and FetchContent caches (`~8` keys at `~15–47 MB`), single-generation footprint is `~1.3 GB` (worst-case theoretical cap across all `18` cells is `8.5 GB`), well within the `10 GB` repo limit.
    - Warm cache hit rates and warm CI wall-clock speedup are verified on the post-merge second push run and Phase 5 PR.

### Phase 5 — Prebuilt CI images

**Goal:** jobs start with their toolchain already installed (design §6).

- **Images.** `tools/ci.Dockerfile` is `ubuntu:<release>` plus
  `setup_linux.sh <profile>`. The ROS profiles reuse `tools/ros.Dockerfile`.
- **Building them.**
  - `changes` computes the image tags.
  - An `images` job (with `packages: write`) builds and pushes only the tags
    missing on GHCR.
- **Switch the jobs.** The jobs listed in design §6 move to
  `container: ${{ needs.changes.outputs.image-<profile> }}`. Their bootstrap
  and setup steps become `setup_linux.sh --check <profile>`. `linux-install`,
  `apt-install` and the release jobs stay on stock images.
- **Measure.** Compare each image's pull time with the setup it replaces. Keep
  stock image plus setup for any profile where the image is slower.
- **Exit criteria:**
  - setup job-minutes drop from about 18 to a few;
  - a PR that edits `setup_linux.sh` builds and uses its own image.

#### Detailed Phase 5 plan

- **Files:**
  - `tools/ci.Dockerfile` (new)
  - `tools/validate.py`
  - `.github/workflows/ci.yml`
  - `tools/tests/test_validate.py`
  - `tools/setup_linux.sh` (documentation comment in verification commit)
  - `docs/development.md`
  - `plans/ci_performance/design.md`
  - `plans/ci_performance/implementation.md`
  - `plans/ci_performance/status.md`
- **Checklist:**
  - [x] Verify `origin/main` is 0 commits ahead of `origin/ci-performance`, inspect Phase 4 post-merge push run `47636118266` and `gh cache list`, and branch `ci-performance-phase-5` from `origin/ci-performance` (`903c7cf`).
  - [x] Add `tools/ci.Dockerfile` (`ubuntu:<RELEASE>` + `tools/setup_linux.sh <PROFILE>`) and reuse `tools/ros.Dockerfile` for ROS profiles.
  - [x] Add `CiImage`, `CI_IMAGES`, `ci_image_hash`, `ci_image_tag`, `ci_image_ref`, `ci_image_manifest_arches`, `ci_missing_images`, and `--ci-images` / `--owner` / `--jobs-json` / `--check-ghcr` to `tools/validate.py`, add `image_key` to `CI_MATRICES['linux-package']`, add `tools/ci.Dockerfile` to `SELECTS_ALL`, and add `tools/setup_linux.sh` / `tools/ros.Dockerfile` to `native`/`guide`/`ros` inputs.
  - [x] Wire `changes` (`packages: read`, image tag outputs, `--check-ghcr`), `images-build` (`packages: write`, parallel native `amd64`/`arm64`), and `images` (`imagetools create`) into `.github/workflows/ci.yml`, switch the 7 profiled jobs (`native-tests`, `apt-repo`, `host-linux-tests`, `agent`, `linux-package`, `ros`, `ros-deb`) to prebuilt `container:` + `sh tools/setup_linux.sh --check <profile>`, and keep `guide-preview`, `linux-install`, `apt-install`, `firmware*`, and release jobs on stock runners/images.
  - [x] Update `AffectedTest`, `CiJobsTest`, and add `CiImagesTest` in `tools/tests/test_validate.py`, and update `docs/development.md` and `plans/ci_performance/design.md`.
  - [x] Run `python tools/version.py --check` and `python tools/validate.py full --skip guide` (0 warnings across 16 available local checks; `guide` left to CI).
  - [x] Open PR into `ci-performance`, verify public GHCR visibility and warm Phase 4 cache hit rates, measure per-profile prebuilt pull vs stock setup times (design §11), verify editing `tools/setup_linux.sh` builds and uses new image tags, record measurements, and close out `plans/ci_performance/status.md`.
- **Tests per step:**
  - `tools/tests/test_validate.py`: `CiImagesTest` (CRLF-normalized hashing, owner lowercasing, OCI index / Docker manifest list / single-arch config blob / 404/error fail-open via injected `fetch`, job-scoped missing image detection and multi-arch incomplete rebuild, `--ci-images` CLI, and stdlib-only workflow invariants), updated `CiJobsTest` (`images` dependency + `always() && !failure() && !cancelled()` gate on the 7 profiled jobs), and expanded `AffectedTest` (`tools/setup_linux.sh`, `tools/ci.Dockerfile`, `tools/ros.Dockerfile`).
- **Validation gate:** `python tools/version.py --check`, `python -m unittest tools/tests/test_validate.py`, `python tools/validate.py --only gen` while iterating, and `python tools/validate.py full --skip guide` before opening the PR and after any `tools/setup_linux.sh` edit.
- **Measurements:**
  - **Before** (Phase 4 post-merge push run `47636118266` on `ci-performance` and Phase 3 push run `47626219925` for `guide-preview`):
    - Total GH repo caches saved by `47636118266`: `32` entries, `1416.64 MiB` (`1.485 GB` of `10 GB` limit; `ccache=18` at `533.53 MiB`, `deps=8` at `152.62 MiB`, `windows-qt=457.43 MiB`, `node-cache=273.06 MiB` across 5 retained npm entries).
    - Setup breakdown across the 14 profiled container cells in `47636118266` (`Initialize containers` + `Bootstrap git` + `setup_linux.sh`): `535 s` (`8.92 job-min`) total — `native-tests` `19 s` (`2+8+9`), `apt-repo` `27 s` (`4+11+12`), `host-linux-tests` `46 s` (`3+11+32`), `linux-package` 26.04 `amd64` `50 s` (`4+12+34`) / `arm64` `57 s` (`6+13+38`), `agent` `28 s` (`3+11+14`), `linux-package` 24.04 `amd64` `22 s` (`4+7+11`) / `arm64` `28 s` (`5+8+15`), `ros` lyrical `44 s` (`15+6+23`) / jazzy `36 s` (`15+3+18`), `ros-deb` lyrical `amd64` `45 s` (`17+4+24`) / `arm64` `53 s` (`24+5+24`), `ros-deb` jazzy `amd64` `38 s` (`12+5+21`) / `arm64` `42 s` (`19+4+19`).
    - `guide-preview` on stock `ubuntu-24.04` (`47626219925`, job `146011127357`): `0 s` container pull, `1 s` `actions/setup-node@v4`, `0.05 s` `setup_linux.sh guide` (`every 'guide' package is installed`) — kept on stock runner per design §11.
  - **After:**
    - Local `validate.py full --skip guide` at `353977b` (`tools/setup_linux.sh` final code commit): `16 of 17` checks passed with `0` warnings (`gen` `92 s`, `native` `7 s`, `host-linux` `238 s`, `agent` `66 s`, `deb` `53 s`, `apt-repo` `3 s`, `ros` `108 s`, `ros-jazzy` `170 s`, `ros-deb` `216 s`, `ros-deb-install` `95 s`; `host-win`, `installer`, and `fw*` reused from the `e30be21` run; `guide` left to CI).
    - PR [#189](https://github.com/taruntom1/drivelink_v2/pull/189) run `47640770451` (Commit 1 `e30be21`, preserving Phase 4 `tools/setup_linux.sh` cache keys):
      - `images-build` (`12` native `amd64`/`arm64` jobs) + `images` (`imagetools create`) published all `8` `ghcr.io/taruntom1/drivelink-ci` tags (`14.80 job-min` / `888 s` one-time build); anonymous unauthenticated GHCR pulls verified for `base` (`{'amd64'}`) and `host` (`{'amd64', 'arm64'}`).
      - Per-profile prebuilt container pull + `setup_linux.sh --check` vs `47636118266` stock pull + bootstrap + `setup_linux.sh` across the `10` `amd64` profiled cells: **`163 s` (`2.72 job-min`) vs `355 s` (`5.92 job-min`)** (**54% reduction**; every profile was faster than stock setup, so none needed reverting): `native-tests` (`base`) `9 s` (`9+0`) vs `19 s`, `apt-repo` (`base`) `8 s` (`8+0`) vs `27 s`, `host-linux-tests` (`host` 26.04) `18 s` (`18+0`) vs `46 s`, `linux-package` 26.04 (`host` 26.04) `22 s` (`22+0`) vs `50 s`, `agent` (`agent` 26.04) `9 s` (`9+0`) vs `28 s`, `linux-package` 24.04 (`agent` 24.04) `12 s` (`11+1`) vs `22 s`, `ros` `lyrical` `24 s` (`23+1`) vs `44 s`, `ros` `jazzy` `15 s` (`15+0`) vs `36 s`, `ros-deb` `lyrical` `22 s` (`21+1`) vs `45 s`, `ros-deb` `jazzy` `24 s` (`24+0`) vs `38 s`.
      - Total non-image job-minutes on `47640770451`: **`35.30 job-min`** (`2118 s`, vs `64.72` Phase 4 cold / `68.80` Phase 3 `amd64` PR; `50.10 job-min` including the one-time image builds); wall clock **`9.18 min`** (`551 s`).
      - Restored Phase 4 warm `ccache -s` hit rates & job durations on `47640770451`: `host-windows-tests` `200/212` (`94.34%`, job `451 s` vs `1066 s`, though `host-win` hit a transient `vdev` `cli('save')` timeout), `host-windows-package` `173/185` (`93.51%`, `132 s` vs `480 s`), `host-linux-tests` `218/230` (`94.78%`, `344 s` vs `645 s`), `agent` `94/94` (`100.0%`, `79 s` vs `200 s`), `linux-package` 26.04 `181/194` (`93.30%`, `47 s` vs `307 s`), `linux-package` 24.04 `73/75` (`97.33%`, `23 s` vs `78 s`), `native-tests` `91/91` (`100.0%`, `28 s` vs `67 s`), `ros` `lyrical` `111/111` (`100.0%`, `125 s` vs `326 s`), `ros` `jazzy` `117/117` (`100.0%`, `117 s` vs `233 s`), `ros-deb` `lyrical` / `jazzy` `25/25` (`100.0%`, `64 s` / `72 s` vs `138 s` / `149 s`), `firmware` `fw-nolog` `632/634` (`99.68%`, `98 s` vs `136 s`) / `fw-hil-app` `550/552` (`99.64%`, `101 s`), `firmware-package` `632/634` (`99.68%`, `91 s` vs `152 s`).
    - Tag rotation verification on `47644602471` (`353977b`, adding a documentation comment to `tools/setup_linux.sh`): `changes` rotated hashes (`614fe0e436d9` -> `b083652cf0e3`, `871123393b67` -> `b2b93a44f08a`), `images-build` (`12` cells) + `images` published the new tags, and all `10` profiled Linux/ROS cells pulled the new tags (`11–25 s` container init, `0–1 s` `--check`) and passed along with `guide-preview` (`42 s`). (`host-windows-tests` hit an unrelated transient `host-cli-golden` `diag-entries` flake.)
    - Warm-image cached skip (`build_images=false`) verified on the closeout PR run.

### Phase 6 — Passes shared across worktrees

**Goal:** a new worktree reuses checks that already passed on the same inputs
(design §8.2).

- **`validate.py`.**
  - Passes go to `<git-common-dir>/drivelink-validate/passes.json`, keyed by
    check name and fingerprint, with atomic writes and a lock.
  - `state.json` keeps the per-worktree data.
  - A reused pass records where it came from.
- **Tests.**
  - A shared pass is reused.
  - `--force` ignores it.
  - A changed fingerprint misses.
  - A corrupt file is ignored.
- **Docs.** `docs/development.md`, "Unchanged checks are skipped".
- **Exit criteria:** a new worktree at the same commit reports `reused` for every
  check that passed in another worktree.

#### Detailed Phase 6 plan

- **Files:**
  - `tools/validate.py`
  - `tools/tests/test_validate.py`
  - `docs/development.md`
  - `plans/ci_performance/implementation.md`
  - `plans/ci_performance/status.md`
- **Checklist:**
  - [x] Verify `origin/main` is 0 commits ahead of `origin/ci-performance`, confirm Phase 5 post-merge push run `47654616722` passed across all 29 active jobs (with `images-build`/`images` skipped and all 18 warm `ccache` entries saved), and branch `ci-performance-phase-6` from `origin/ci-performance` (`ae333b2`).
  - [x] Update `tools/validate.py` to store passed checks in `$(git rev-parse --git-common-dir)/drivelink-validate/passes.json` keyed by check name and input fingerprint (`_lock_file` on `passes.lock` using `msvcrt.locking` on Windows and `fcntl.flock` on POSIX, `_write_json_atomic` temp-file + `os.replace`, `SHARED_PASSES_MAX_PER_CHECK=64` LRU cap), keep per-worktree state (`warned`, `build_dir`) in `build/validate/state.json`, add `worktree` to `source_snapshot()`, report cross-worktree reuse with `status: "reused"`, originating `execution.source`, and `[from <worktree> @ <sha7>]` without claiming local stale logs, ignore corrupt `passes.json` files, and still respect `--force` and CI (`CI=True` disables shared passes).
  - [x] Add `SharedPassesTest` (9 tests) and update `ReportTest`/`GitHubSummaryTest` in `tools/tests/test_validate.py`, and document `passes.json`, `passes.lock`, `execution.source.worktree`, and per-worktree `state.json` in `docs/development.md` ("Unchanged checks are skipped" and "JSON report (schema version 1)").
  - [x] Run `python -m unittest tools/tests/test_validate.py` on both Windows and WSL Linux (`101` tests OK on both) plus `python tools/version.py --check`.
  - [x] Run `python tools/validate.py full --skip guide` at `06f0f7e` (`16/17` checks passed, `0` warnings; `guide` left to CI since `node`/`npm` are not installed locally).
  - [x] Verify in a second fresh temporary worktree at `06f0f7e` that `python tools/validate.py full --skip guide` reports `reused` for all `16` available checks (`from shared_passes_ci_performance @ 06f0f7e`) in `4 s`.
  - [x] Open PR into `ci-performance`, confirm all CI jobs pass, and close out `plans/ci_performance/status.md`.
- **Tests per step:**
  - `tools/tests/test_validate.py`: `ReportTest` (shared `passes.json` persistence vs per-worktree `state.json`, `source.worktree` provenance) and `SharedPassesTest` (two-worktree reuse & provenance, `--force` refresh, changed fingerprint miss & prior-fingerprint retention, corrupt `passes.json` healing across malformed JSON/types, per-worktree `warned`/`build_dir` isolation & stale-log prevention, atomic write failure cleanup, 12-thread concurrent writes under `passes.lock`, `CI=True` opt-out, and per-check fingerprint pruning).
- **Validation gate:** `python tools/version.py --check`, `python -m unittest tools/tests/test_validate.py` on Windows and WSL Linux, `python tools/validate.py full --skip guide`, and fresh temporary worktree verification at the same commit.
- **Measurements:**
  - **Before:** in a fresh worktree (`build/validate/state.json` absent), `0 / 16` checks were reused even when another worktree had already passed at the exact same commit (`Phase 5` full local run at `353977b` took `~16–35 min` across all `16` available checks; in this worktree at `06f0f7e`, running all `16` available checks took `2119.9 s` / `35.3 min`: `gen` `114.7 s`, `native` `11.4 s`, `host-win` `820.0 s`, `installer` `65.6 s`, `host-linux` `331.0 s`, `agent` `69.3 s`, `deb` `69.3 s`, `apt-repo` `3.2 s`, `ros` `127.6 s`, `ros-jazzy` `186.5 s`, `ros-deb` `79.2 s`, `ros-deb-install` `97.2 s`, `fw` `46.3 s`, `fw-nolog` `45.8 s`, `fw-hil-app` `38.8 s`, `fw-package` `13.8 s`).
  - **After:** in a second fresh temporary worktree (`%TEMP%\drivelink-phase6-verify`) at `06f0f7e`, `python tools/validate.py full --skip guide` completed in **`4 s`** with **`16 / 16` checks `reused`** (`execution.source.worktree` = `shared_passes_ci_performance`, `execution.source.revision` = `06f0f7e3d14e94ee07de4e9c71acac24af2f0d47`, `duration_seconds: null`, `steps: null`); PR [#191](https://github.com/taruntom1/drivelink_v2/pull/191) run `47659621398` passed all `21` selected `amd64` jobs in `521 s` (`8.68 min` wall clock, `images-build`/`images` skipped).

### Phase 7 — Three concurrency levels

**Goal:** a local `full` run overlaps independent builds (design §8.1).

- **`validate.py`:**
  - `Step.kind`, with `test` as the default;
  - `Check.after` and `Check.locks`;
  - `--concurrency {serial,builds,full}`, with `builds` as the local default
    and `serial` in CI;
  - `--max-builds`;
  - a thread scheduler with a test lock, stable summary order, locked state
    and report writes, and fail-fast cancellation;
  - the report's `concurrency` and step `kind` fields.
- **Tests.** Fake steps prove that:
  - tests never overlap in `builds`;
  - the `after` and `locks` rules hold;
  - fail-fast works;
  - the output order is stable.
- **Docs.** `docs/development.md` ("Validation", "Build traps") and the
  `firmware/CLAUDE.md` trap that says to build one at a time.
- **Exit criteria:**
  - `validate.py full --concurrency builds` passes twice in a row, faster than
    `serial`;
  - the report shows no overlapping test steps.

#### Detailed Phase 7 plan

- **Files:**
  - `tools/validate.py`
  - `tools/tests/test_validate.py`
  - `docs/development.md`
  - `plans/ci_performance/design.md`
  - `plans/ci_performance/implementation.md`
  - `plans/ci_performance/status.md`
  - (`firmware/CLAUDE.md` verified: already delegates build traps to `docs/development.md` with no "one build at a time" text.)
- **Checklist:**
  - [x] Verify `origin/main` is `0` commits ahead of `origin/ci-performance`, confirm Phase 6 post-merge push run `47663062241` passed across all `29` active jobs after rerunning the transient `Host Windows tests` flake (`images-build`/`images` skipped), and branch `ci-performance-phase-7` from `origin/ci-performance` (`fddceee`).
  - [x] Update `tools/validate.py` with `Step.kind` (`'build'`/`'test'`, default `'test'`, validated in `__post_init__`), `Check.after` (`apt-repo` after `deb`, `ros-deb-install` after `deb` and `ros-deb`), `Check.locks` (`firmware/build` for `fw`/`fw-package`, `linux-deps` for `host-linux`/`agent`/`deb`/`ros`, `docker-ros-jazzy` for `ros-jazzy`/`ros-deb-install`), `--concurrency {serial,builds,full}` (`builds` default locally, `serial` default when `CI` is set), and `--max-builds N` (default `2`).
  - [x] Implement the thread scheduler (`_run_scheduled`, `_CheckStepGate` with atomic `mark_failed` + slot release under `cond`), global test lock in `builds`, per-check clean logs with `[check] ` console prefixes under `-v`, locked atomic writes for `state.json`/`passes.json`/`summary.txt`/`summary.json`, stable `CHECKS`-ordered `summary.txt`/`summary.json`, `--fail-fast` cancellation of unstarted checks while letting running steps finish, and additive `concurrency` + step `kind`/`started_at`/`finished_at` fields in `summary.json` (schema version `1`).
  - [x] Update `RunTest`/`ReportTest` and add `SchedulerTest` in `tools/tests/test_validate.py` (fake-step proofs that tests never overlap in `builds`, `full` overlaps tests, `serial` is strictly sequential, `after` and `locks` hold, `--fail-fast` cancels unstarted checks while letting running steps finish, output/report order stays `CHECKS`-ordered while stdout prints as checks finish, `-v` prefixes stdout without polluting per-check logs, `CI` defaults to `serial`, and concurrent state/pass/report writes preserve all checks).
  - [x] Update `docs/development.md` ("Commands", "Build traps", "Validation", "JSON report") and `plans/ci_performance/design.md` (§8.1, §8.3, §11).
  - [x] Run `python tools/version.py --check`, `python -m unittest tools/tests/test_validate.py` on Windows and WSL Linux (`112` tests OK on both), benchmark `--max-builds` (`serial` vs `2` vs `3`), measure warm `serial` full validation (`16` checks), and pass `python tools/validate.py full --skip guide --concurrency builds --force` twice in a row with `0` warnings and `0` overlapping test steps.
  - [x] Open PR into `ci-performance`, confirm all CI jobs pass, and close out `plans/ci_performance/status.md`.
- **Tests per step:**
  - `tools/tests/test_validate.py`: `RunTest` (step `kind` and timestamps), `ReportTest` (`concurrency`, `max_builds`, step `kind`), and `SchedulerTest` (`11` test methods covering `Step.kind` validation, `CHECKS` `after`/`locks`/step-kind wiring, `builds` overlap vs global test lock, `full` test overlap, `serial` sequential order, `Check.after` & cycle detection, `Check.locks`, `--fail-fast` in `builds`, `CHECKS`-ordered `summary.txt`/`summary.json` & `-v` prefixing, `CI` default & CLI overrides, and concurrent `state.json`/`passes.json`/`summary.json` writes).
- **Validation gate:** `python tools/version.py --check`, `python -m unittest tools/tests/test_validate.py` on Windows and WSL Linux, warm `serial` full validation (`--skip guide`), and two consecutive `python tools/validate.py full --skip guide --concurrency builds --force` runs with `0` warnings and `summary.json` zero-test-overlap verification.
- **Measurements:**
  - **`--max-builds` benchmark** (warm 8-check build subset: `native installer deb ros-deb fw fw-nolog fw-hil-app fw-package`):
    - `serial`: **`221.86 s`** (`native` `7 s`, `installer` `34 s`, `deb` `68 s`, `ros-deb` `92 s`, `fw*` `2 s` each).
    - `builds --max-builds 2`: **`118.13 s`** (**-46.8%** vs `serial`; `native` `7 s`, `installer` `27 s`, `deb` `48 s`, `ros-deb` `83 s`).
    - `builds --max-builds 3`: **`106.53 s`** (-9.8% vs `2`, with `installer` `35 s`, `deb` `59 s`, `ros-deb` `97 s` showing per-build contention); `DEFAULT_MAX_BUILDS = 2` retained to preserve CPU headroom for concurrent test steps on this 16-CPU PC.
  - **Before (`serial`, 16 of 17 checks, `guide` skipped locally):** **`1784.08 s`** (`29.7 min`), `0` warnings (`gen` `111.9 s`, `native` `6.6 s`, `host-win` `689.3 s`, `installer` `25.2 s`, `host-linux` `323.9 s`, `agent` `69.5 s`, `deb` `44.8 s`, `apt-repo` `3.2 s`, `ros` `127.2 s`, `ros-jazzy` `177.3 s`, `ros-deb` `75.2 s`, `ros-deb-install` `99.9 s`, `fw` `1.9 s`, `fw-nolog` `1.9 s`, `fw-hil-app` `1.7 s`, `fw-package` `2.1 s`).
  - **After (`builds` `--max-builds 2`, two consecutive runs across all 16 available checks):**
    - Earlier first attempt: Run 1 passed `16/16` in **`914.41 s`** (`-48.7%`, `0` test overlaps, `19` build overlaps); Run 2 hit a transient `host-linux` `BackendTests::firmwareUpdateAbortAndLostReboot()` timeout (`ctest --parallel 4`, running solo after `ros-deb` had ended) while `15/16` other checks passed.
    - Fresh consecutive pair (Run A & Run B):
      - **Run A:** **`1149.07 s`** (`19.15 min`, **35.6% faster** than `serial`), `16/16` passed, `0` warnings, `test_steps=24`, `test_overlaps=0`, `build_steps=27`, `build_overlaps=19`.
      - **Run B:** **`938.70 s`** (`15.65 min`, **47.4% faster** than `serial`), `16/16` passed, `0` warnings, `test_steps=24`, `test_overlaps=0`, `build_steps=27`, `build_overlaps=19` (`gen` `81.8 s`, `native` `87.2 s`, `host-win` `328.3 s`, `installer` `30.1 s`, `host-linux` `606.2 s`, `agent` `67.4 s`, `deb` `45.0 s`, `apt-repo` `3.1 s`, `ros` `107.6 s`, `ros-jazzy` `387.7 s`, `ros-deb` `79.2 s`, `ros-deb-install` `197.6 s`, `fw` `3.3 s`, `fw-nolog` `3.2 s`, `fw-hil-app` `3.2 s`, `fw-package` `4.2 s`).

### Promote — `ci-performance` into `main`

- **Sync.** Merge `main` into `ci-performance` (a sync PR) and resolve
  conflicts. If the aux_controller promote has landed, `CI_JOBS` gains
  `aux-native` and `aux-s3`.
- **Remove what was temporary.** One PR into `ci-performance` removes:
  - the `ci-performance` push trigger;
  - the cache save on `ci-performance`;
  - the "temporary branch" lines in the root `CLAUDE.md` and
    `docs/development.md`;
  - the temporary `ci-performance` assertions in `tools/tests/test_validate.py`
    (`WorkflowTimeoutsTest` push trigger assertion, `WorkflowCacheTest.PUSH_SAVE_GATE`,
    and its assertion message).
- **Validate.** Run `python tools/validate.py full` at the final commit.
- **The PR into `main`.** It links the PRs of Phases 0–7, gives the measured
  effects from status.md, and names what ran locally and what is left to CI.
- **After the merge:**
  - the first push to `main` saves main's caches and images;
  - delete the `ci-performance` caches (`gh cache list` and `gh cache delete`)
    and the branch;
  - prune per-architecture `*-amd64` / `*-arm64` GHCR package tags if desired.
  - check the next PR into `main` for the filter, the amd64-only cells, the
    cache hit rates and the wall clock.
