# Build, validation and CI performance — Status

[Design](design.md) · [Implementation plan](implementation.md).

- **Branches.** The integration branch is `ci-performance`. Each phase is a PR
  from `ci-performance-phase-<N>` into it.
- **Promotion.** The promote PR merges `ci-performance` into `main`.

States: planned, in progress, in review, merged. A phase split into
sub-phases has one row per sub-phase (`4a`, `4b`, …) in place of its own.

| Phase | Scope | State | PR |
|---|---|---|---|
| 0 | Baseline, timings and timeouts | merged | [#180](https://github.com/taruntom1/drivelink_v2/pull/180) |
| 1 | Builds that stay incremental | merged | [#181](https://github.com/taruntom1/drivelink_v2/pull/181) |
| 2 | ccache everywhere, locally | merged | [#182](https://github.com/taruntom1/drivelink_v2/pull/182) |
| 3 | CI job selection (path filter, amd64 on PRs, no `fw` job) | merged | [#183](https://github.com/taruntom1/drivelink_v2/pull/183) |
| 4 | Compiler and FetchContent caches in CI | merged | [#186](https://github.com/taruntom1/drivelink_v2/pull/186) |
| 5 | Prebuilt CI images | merged | [#189](https://github.com/taruntom1/drivelink_v2/pull/189) |
| 6 | Passes shared across worktrees | merged | [#191](https://github.com/taruntom1/drivelink_v2/pull/191) |
| 7 | Three concurrency levels | merged | [#192](https://github.com/taruntom1/drivelink_v2/pull/192) |
| Review | Pre-promotion audit fixes (H1–H2, M1–M6, L1–L6, ROS activate state seeding) | merged | [#194](https://github.com/taruntom1/drivelink_v2/pull/194) |
| Promote | `ci-performance` → `main` | in review | [#196](https://github.com/taruntom1/drivelink_v2/pull/196) |

## Baseline

Measured on 2026-12-06, before any phase. The detail is in
[design §1.1](design.md#11-what-was-measured).

| Measure | Value |
|---|---|
| PR CI wall clock (full run on `main`) | 15–18 min |
| CI job-minutes per full run | 80 (29 jobs) |
| Host Windows tests job | 14.6–18.4 min (`host-win` 1027 s; ~13 min compile) |
| Setup and container pulls per run | ~18 job-min |
| Local `host-win`, warm | 6.5–7.7 min (~85 objects recompile per commit) |
| Local `gen` | 40–58 s |
| New worktree `host-win` build | 345 objects, cold (no Windows or WSL ccache) |

## Handoffs

There is one short note per finished phase or sub-phase. It records:
- what later phases can now use, with links;
- the measured effect against the baseline;
- known limits;
- deviations from the design.

See Continuity in the [implementation plan](implementation.md#continuity).

### Phase 0 — Baseline, timings and timeouts ([#180](https://github.com/taruntom1/drivelink_v2/pull/180))

- **Available to later phases:**
  - `build/validate/summary.json` now records additive `steps: [{title, duration_seconds}]` per executed check ([JSON report](../../../docs/development.md#json-report-schema-version-1)).
  - Under GitHub Actions, `tools/validate.py` appends a per-check and per-step Markdown timing table to `$GITHUB_STEP_SUMMARY` ([CI docs](../../../docs/development.md#ci-githubworkflowsciyml-and-githubworkflowsdocsyml)).
  - `ci-performance` is a temporary push trigger in `.github/workflows/ci.yml` so merged phase PRs run the full CI suite and produce step summaries before promotion.
  - All 17 CI jobs have job-level `timeout-minutes` (~3× measured max, 10-minute floor; Windows test/package steps keep 45/30-minute step timeouts inside 55/35-minute job timeouts).
- **Measured effect:**
  - Recorded baseline CI durations across runs `47561664435`, `47551139364`, `47522290110` (`host-windows-tests` 659–1092 s, `host-linux-tests` 557–628 s, `host-windows-package` 280–443 s, `ros` 212–316 s) and Phase 0 local cold-worktree timings across 16 of 17 `validate.py` checks (`host-win` 793.8 s with 473.1 s build and 246.4 s ctest+integration, `host-linux` 396.0 s, `ros-jazzy` 306.7 s, `ros-deb` 296.2 s, `ros` 237.8 s).
- **Known limits:**
  - `steps` is `null` for checks that did not execute in the current invocation (`reused`, `unavailable`, `not_selected`, `skipped_after_failure`).
  - Step `kind` (`build` / `test`) is deferred to Phase 7.
  - The `ci-performance` push trigger (in `.github/workflows/ci.yml`, `CLAUDE.md`, `docs/development.md`) is temporary and must be removed in the promote PR.
  - Locally on this Windows PC, `guide` was skipped because `node`/`npm` are not installed (`guide-preview` runs in CI).
- **Deviations from the design:** none.

### Phase 1 — Builds that stay incremental ([#181](https://github.com/taruntom1/drivelink_v2/pull/181))

- **Available to later phases:**
  - `drivelink::agent::buildVersion()` ([`host/agent/src/version.hpp`](../../../host/agent/src/version.hpp)) and `drivelink::vdev::buildId()` / `drivelink::vdev::version()` ([`host/vdev/src/build_info.hpp`](../../../host/vdev/src/build_info.hpp)) are generated via `file(CONFIGURE)` into single TUs (`agent_version.cpp`, `vdev_build_info.cpp`), matching `drivelink_version.hpp` in `host/gui/CMakeLists.txt`.
  - Compiler flag sets (`DEFINES`) for `drivelink_agent_core`, `agent_tests`, `drivelink-agent`, and `drivelink-vdev` no longer change per commit, so ccache (Phases 2 and 4) can hit on every non-version TU across commits.
- **Measured effect:**
  - Empty-commit incremental rebuild on `linux` (WSL) dropped from `18` compiles / `43` steps / `81.4 s` to `3` compiles (`agent_version.cpp`, `vdev_build_info.cpp`, `app_settings.cpp`) / `28` steps / `24.7 s`.
  - Empty-commit incremental rebuild on `windows-mingw` dropped from `4` compiles / `25` steps / `294.9 s` to `2` compiles (`vdev_build_info.cpp`, `app_settings.cpp`) / `23` steps / `239.4 s`.
  - No-change reconfigure rebuilds execute `0` compiles and `0` links (`0.89 s` Windows, `4.74 s` Linux).
- **Known limits:**
  - Qt 6's `qt6_import_qml_plugins` rewrites `*_conf.cmake` at configure time, causing `ninja -n` to report `80` speculative `AUTOMOC`/QML steps even with no code changes (`restat = 1` prunes them during `cmake --build`).
  - `windows-mingw` commit-only rebuilds still spend `~239 s` linking `drivelink-gui.exe` and `6` `gui_*_tests.exe` targets in Debug mode because `app_settings.cpp` updates `libdrivelink_gui_backend.a`.
- **Deviations from the design:** none.

### Phase 2 — ccache everywhere, locally ([#182](https://github.com/taruntom1/drivelink_v2/pull/182))

- **Available to later phases:**
  - `tools/validate.py` exports `CCACHE_WIN_VERSION` (`4.14.4`), `CCACHE_WIN_SHA256`, `CCACHE_WIN_URL`, `windows_ccache_dir()`, `find_ccache()`, `ccache_env()`, and `check_ccache_status()` ([ccache docs](../../../docs/development.md#validation-toolsvalidatepy)).
  - `tools/setup_windows.py ccache [--check] [--force] [--dir DIR]` downloads, SHA-256-verifies, and unpacks the pinned Windows `ccache` binary to `%LOCALAPPDATA%/drivelink/tools/ccache-4.14.4/` ([Windows tools docs](../../../docs/development.md#windows-tools-toolssetup_windowspy)), ready for `.github/actions/ccache` in Phase 4.
  - `tools/setup_linux.sh` installs `ccache` in the `base` profile (covered by every Linux/WSL profile and `--check`, ready for Phase 5 images).
  - Native Linux `plan_host` and `plan_agent` pass `-DFETCHCONTENT_BASE_DIR` when `DRIVELINK_DEPS_CACHE` is set (ready for Phase 4 CI FetchContent caching).
  - `build/validate/summary.json` records additive `ccache` (`"on"`, `"off"`, or `null`) per check while keeping schema version `1` ([JSON report](../../../docs/development.md#json-report-schema-version-1)).
- **Measured effect:**
  - In a second fresh temporary worktree (`phase2-ccache-tmp`):
    - UCRT64 (`native`): `91 / 91` hits (`100.0%` Direct); total `15.0 s` (`3.5 s` build vs `31.3 s` warming and `42.5 s` Phase 0).
    - MinGW (`host-win`): `194 / 215` hits (`90.23%`: `184` direct, `10` preprocessed, `21` misses); total `615 s` (vs `668.6 s` warming and `793.8 s` Phase 0 cold; no longer builds cold).
    - WSL (`host-linux` + `agent`): `305 / 324` hits (`94.14%`: `292` direct, `13` preprocessed, `19` misses); `host-linux` total `317.4 s` (`64.9 s` build vs `196.4 s` warming), `agent` total `67.2 s` (`3.0 s` build vs `148.7 s` Phase 0).
  - Local `validate.py full --skip guide` passed all `16` available checks with `0` warnings and `ccache: "on"` on every compiling check (`native` `7.6 s`, `host-win` `460.9 s`, `installer` `176.2 s`, `deb` `229.5 s`, `ros` `298.7 s`, `ros-jazzy` `347.6 s`, `ros-deb` `249.2 s`, `ros-deb-install` `153.8 s`, `fw` `37.4 s`, `fw-nolog` `36.9 s`, `fw-hil-app` `31.0 s`, `fw-package` `11.3 s`).
- **Known limits:**
  - Debug linking (`ld.exe`) on Windows and test execution runtime remain the dominant floor in warm `host-win` (`~461 s`–`615 s`) and `host-linux` (`~317 s`) runs.
  - On this Windows PC, `guide` was skipped locally because `node`/`npm` are not installed (left to CI).
- **Deviations from the design:**
  - Inside WSL, `linux_probe()` creates a per-worktree `~/.cache/drivelink/<worktree_key>/src` symlink pointing to the Windows checkout and sets `CCACHE_BASEDIR` to `~/.cache/drivelink/<worktree_key>/` instead of `/mnt/.../<worktree>`. Because the WSL build directory sits on the Linux filesystem outside the Windows worktree, pointing `CCACHE_BASEDIR` at `/mnt/...` left the distinct worktree folder name in relative paths (`28.70%` hit rate in initial testing); unifying `src` and the build dir under `<worktree_key>` raised WSL cross-worktree hits to `94.14%` ([design §5.2](design.md#52-how-it-is-switched-on)).

### Phase 3 — CI job selection ([#183](https://github.com/taruntom1/drivelink_v2/pull/183))

- **Available to later phases:**
  - `tools/validate.py --affected [REV] [--all-arches]` prints a single JSON object `{checks, jobs, arches, matrices}` driven by `CI_JOBS`, `CI_ARCHES`, `PR_ARCHES`, `CI_MATRICES`, `SELECTS_ALL`, and `check_pathspec` ([CI docs](../../../docs/development.md#ci-githubworkflowsciyml-and-githubworkflowsdocsyml)).
  - `.github/workflows/ci.yml` runs the `changes` job on every `pull_request` (`opened`, `synchronize`, `reopened`, `labeled`), `push`, `v*` tag, and `workflow_dispatch`; PRs run only affected jobs and `amd64` matrix cells unless labelled `ci:full` (which passes `--all-arches` to include `arm64`), while pushes, tags, `workflow_dispatch`, changes under `.github/` or `tools/validate.py`, and git errors fail open to every job on both architectures.
  - `tools/apt_repo.py build --complete [ARCH ...]` (fed via `DRIVELINK_APT_ARCHES` in `plan_apt_repo()`) verifies either the 13 `amd64` packages on PRs or all 26 `amd64`+`arm64` packages on pushes/tags/`ci:full` ([apt repo docs](../../../packaging/apt/README.md#how-it-is-built-and-published)).
  - The `firmware` CI matrix keeps `fw-nolog` and `fw-hil-app` while `firmware-package` serves as the zero-warning main firmware build (`fw` stays in `tools/validate.py` for local iteration).
- **Measured effect:**
  - Baseline full push runs on `ci-performance`: `29` jobs ran (`79.10`–`88.68` job-min, `14.10`–`18.77` min wall; `8` `arm64` cells = `11.63`–`14.47` job-min; `idf.py build (firmware)` = `2.15`–`2.50` job-min).
  - PR [#183](https://github.com/taruntom1/drivelink_v2/pull/183) `amd64`-only run (`47620972451`): `21` jobs ran (`0` `arm64` cells, `0` `fw` job), `68.80` job-min (`17.58` min wall).
  - PR [#183](https://github.com/taruntom1/drivelink_v2/pull/183) `ci:full` run (`47622489709`): `29` jobs ran (added all `8` `arm64` cells = `13.32` job-min, `0` `fw` job), `82.02` job-min (`17.33` min wall).
  - Throwaway plans-only PR [#184](https://github.com/taruntom1/drivelink_v2/pull/184) (`47620997020`, closed and branch deleted): `1` job ran (`Select the jobs to run`, `6 s`), `17` skipped, `10 s` wall (`0.10` job-min).
- **Known limits:**
  - The push-to-`ci-performance` full run (`29` jobs across `amd64` and `arm64`) is triggered when PR #183 merges into `ci-performance`.
  - Locally on this Windows PC, `guide` was skipped because `node`/`npm` are not installed (`guide-preview` passed in CI).
- **Deviations from the design:** none.

### Phase 4 — Compiler and FetchContent caches in CI ([#186](https://github.com/taruntom1/drivelink_v2/pull/186))

- **Available to later phases:**
  - Composite action [`.github/actions/ccache/action.yml`](../../../.github/actions/ccache/action.yml) installs the pinned Windows `ccache` via `tools/setup_windows.py ccache`, exports `CCACHE_DIR`, `CCACHE_BASEDIR`, `CCACHE_NOHASHDIR=1`, `CCACHE_COMPILERCHECK=content`, `CCACHE_MAXSIZE`, and optional `IDF_CCACHE_ENABLE=1`, restores `ccache-<job>-<os>-<arch>-<toolchain-hash>-<run_id>-<attempt>` with prefix fallback, prints `ccache -s` and runs `ccache -z`, and disables ccache (`CCACHE_DISABLE=1`) on `refs/tags/v*` release builds ([CI docs](../../../docs/development.md#ci-githubworkflowsciyml-and-githubworkflowsdocsyml)).
  - `tools/validate.py --deps-key` prints `deps_cache_key()`, emitted by the `changes` job (`deps_key`) and wired via step-level `DRIVELINK_DEPS_CACHE` (normalized to POSIX slashes on Windows in `plan_host()` and `tools/package_win.py`) across all `7` FetchContent CI jobs (`host-windows-tests`, `host-windows-package`, `host-linux-tests`, `agent`, `ros`, `linux-package`, `ros-deb`).
  - All `10` compiling CI jobs (`18` matrix cells) print `ccache -c` / `ccache -s` to `$GITHUB_STEP_SUMMARY` and save caches via `actions/cache/save@v4` only on pushes to `main` or `ci-performance` (temporary for `ci-performance`; removed in the promote PR).
- **Measured effect:**
  - PR [#186](https://github.com/taruntom1/drivelink_v2/pull/186) cold-cache `amd64`-only run (`47632792754` at `c1f3965`): `21` jobs passed, `11.90 min` wall (`714 s` vs `17.58 min` Phase 3 PR `47620972451` and `18.07 min` Phase 3 push `47626219925`), `64.72` job-min (vs `68.80`), `host-windows-tests` `698 s` (vs `1043 s` / `1066 s`).
  - Measured `ccache -s` across all `14` compiling `amd64` cells showed `100.0%` cacheable calls and `0.61%`–`16.74%` usage of per-job `CCACHE_MAXSIZE` (`400M`–`600M`), totaling `~484 MB` (`~575 MB` projected across all `18` cells including `arm64`, or `~1.3 GB` including `windows-qt`, `node-cache`, and FetchContent caches; `8.5 GB` theoretical max across all `18` caps), well within the `10 GB` repo limit.
- **Known limits:**
  - PR runs only restore caches without writing them, so warm hit rates and warm CI build wall-clock reductions are verified on the post-merge second push run and the Phase 5 PR.
  - Locally on this Windows PC, `guide` was skipped because `node`/`npm` are not installed (`guide-preview` passed in CI).
- **Deviations from the design:** none.

### Phase 5 — Prebuilt CI images ([#189](https://github.com/taruntom1/drivelink_v2/pull/189))

- **Available to later phases:**
  - `tools/ci.Dockerfile` builds `ubuntu:<RELEASE>` + `tools/setup_linux.sh <PROFILE>`, while `tools/ros.Dockerfile` serves the `ros` and `ros-deb` profiles (`lyrical`, `jazzy`).
  - `tools/validate.py --ci-images [--owner OWNER] [--jobs-json JSON] [--check-ghcr]` computes content-hashed `ghcr.io/<owner>/drivelink-ci:<profile>-<base>-<hash>` refs (CRLF-normalized SHA-256 over `tools/setup_linux.sh` and the relevant Dockerfile) and inspects GHCR manifests anonymously or with `GHCR_TOKEN` ([CI docs](../../../docs/development.md#ci-githubworkflowsciyml-and-githubworkflowsdocsyml)).
  - `.github/workflows/ci.yml` runs `images-build` (`packages: write`, parallel native `amd64` on `ubuntu-latest` and `arm64` on `ubuntu-24.04-arm`) and `images` (`docker buildx imagetools create`) only when `changes.outputs.build_images == 'true'`; the 7 profiled jobs (`native-tests`, `apt-repo`, `host-linux-tests`, `agent`, `linux-package`, `ros`, `ros-deb`) depend on `[changes, images]`, pull `container: ${{ needs.changes.outputs.image-... }}`, and run `sh tools/setup_linux.sh --check <profile>`.
- **Measured effect:**
  - Across the `10` `amd64` profiled container cells in PR [#189](https://github.com/taruntom1/drivelink_v2/pull/189) (`47640770451`), prebuilt container pull + `setup_linux.sh --check` dropped from `355 s` (`5.92 job-min`, `47636118266`) to **`163 s` (`2.72 job-min`)** (**54% reduction**; every profile pulled faster than stock pull + bootstrap + `setup_linux.sh`, including `host` 26.04 with Qt 6.10 at `18–22 s` vs `46–50 s`).
  - Restoring Phase 4's `47636118266` caches (`32` entries, `1416.64 MiB` / `1.485 GB` of `10 GB`), `47640770451` achieved `93.30%`–`100.0%` `ccache -s` hit rates across all `14` compiling `amd64` cells (`host-windows-tests` `94.34%` in `451 s` vs `1066 s`, `host-windows-package` `93.51%` in `132 s` vs `480 s`, `host-linux-tests` `94.78%` in `344 s` vs `645 s`, `agent` `100.0%` in `79 s` vs `200 s`, `ros` `100.0%` in `117–125 s` vs `233–326 s`, `firmware*` `99.64%`–`99.68%` in `91–101 s`), cutting non-image job-minutes to **`35.30`** (`9.18 min` wall clock including the one-time image builds).
  - Run `47644602471` (`353977b`) verified that editing `tools/setup_linux.sh` rotates the `<hash>`, builds/publishes new tags, and runs all profiled jobs inside them.
- **Known limits:**
  - Locally on this Windows PC, `guide` was skipped because `node`/`npm` are not installed (`guide-preview` passed in CI).
  - `espressif/idf:v5.5.2` (`~50–75 s` container pull across 3 jobs) and clean install containers (`linux-install`, `apt-install`) remain on stock images by design (§6).
- **Deviations from the design:**
  - `guide-preview` stays on stock `runs-on: ubuntu-24.04` instead of a prebuilt `guide` container: measured on `47626219925` (`0 s` pull, `1 s` `setup-node` from toolcache, `0.05 s` `setup_linux.sh guide`), pulling a container would be slower (design §11).
  - Image publishing splits into `images-build` (parallel native `amd64`/`arm64` builds) + `images` (`docker buildx imagetools create`) instead of a single job with QEMU emulation, avoiding slow/flaky QEMU builds on Ubuntu 26.04.

### Phase 6 — Passes shared across worktrees ([#191](https://github.com/taruntom1/drivelink_v2/pull/191))

- **Available to later phases:**
  - `tools/validate.py` exports `SHARED_PASSES_DIR` (`drivelink-validate`), `SHARED_PASSES_FILE` (`passes.json`), `SHARED_PASSES_LOCK` (`passes.lock`), `SHARED_PASSES_MAX_PER_CHECK` (`64`), `git_common_dir()`, `shared_passes_path()`, `_lock_file()`, `_write_json_atomic()`, `load_shared_passes()`, `lookup_shared_pass()`, `record_shared_pass()`, `load_worktree_state()`, `save_worktree_state()`, and `format_reused_note()` ([validation docs](../../../docs/development.md#validation-toolsvalidatepy)).
  - Passed checks are persisted in `$(git rev-parse --git-common-dir)/drivelink-validate/passes.json` under `passes.<check>.<fingerprint>` (atomic writes via `_write_json_atomic` + advisory file and thread locking via `_lock_file` on `passes.lock`), while `build/validate/state.json` keeps only per-worktree state (`warned`, `build_dir`).
  - `source_snapshot()` and `execution.source` now include `worktree` (resolved checkout path); matching passes from another worktree report `status: "reused"` with the originating `execution.source` and `[from <worktree> @ <sha7>]` in the console summary, without claiming stale local logs.
- **Measured effect:**
  - Post-merge Phase 5 push run `47654616722` on `ci-performance` passed across all `29` active jobs (`images-build`/`images` skipped) and saved all `18` warm `ccache` entries.
  - Local `validate.py full --skip guide` at `06f0f7e` passed all `16` available checks (`0` warnings) in `2119.9 s` (`35.3 min`); in a second fresh temporary worktree at `06f0f7e`, `python tools/validate.py full --skip guide` completed in **`4 s`** with **`16 / 16` checks `reused`** (vs `0 / 16` before Phase 6), preserving `execution.source.worktree` = `shared_passes_ci_performance` and `execution.source.revision` = `06f0f7e3d14e94ee07de4e9c71acac24af2f0d47`.
  - PR [#191](https://github.com/taruntom1/drivelink_v2/pull/191) CI run (`47659621398`) passed all `21` selected jobs in **`521 s` (`8.68 min`)** wall clock (`images-build`/`images` skipped); post-merge push run `47663062241` on `ci-performance` passed all `29` active jobs (`images-build`/`images` skipped) after rerunning a transient `Host Windows tests (Qt MinGW 13.1)` timeout.
- **Known limits:**
  - Shared passes are keyed by input fingerprint (`--force` is still required after a toolchain update or when a `reused` check's originating log file in another worktree has since been removed).
  - Locally on this Windows PC, `guide` was skipped because `node`/`npm` are not installed (`guide-preview` passed in CI).
  - `CI` disables `shared_passes_path()` (`None`) because CI runners do not share worktrees and `fingerprint()` returns `None` under `CI`.
- **Deviations from the design:** none.

### Phase 7 — Three concurrency levels ([#192](https://github.com/taruntom1/drivelink_v2/pull/192))

- **Available to later phases:**
  - `tools/validate.py` now supports `Step.kind` (`'build'` / `'test'`, default `'test'`), `Check.after` (`apt-repo` after `deb`, `ros-deb-install` after `deb` and `ros-deb`), `Check.locks` (`firmware/build` for `fw`/`fw-package`, `linux-deps` for `host-linux`/`agent`/`deb`/`ros`, `docker-ros-jazzy` for `ros-jazzy`/`ros-deb-install`), `--concurrency {serial,builds,full}` (default `builds` locally, `serial` when `CI` is set), and `--max-builds N` (default `2`) ([validation docs](../../../docs/development.md#validation-toolsvalidatepy)).
  - The thread scheduler (`_run_scheduled`, `_CheckStepGate`) overlaps up to `--max-builds` `build` steps while keeping a global `test` lock in `builds` mode (`full` overlaps tests too), prints result lines as checks finish, keeps clean per-check logs (`-v` prefixes console lines with `[check] `), performs locked atomic writes for `state.json`/`passes.json`/`summary.txt`/`summary.json`, preserves `CHECKS` order in `summary.txt`/`summary.json`, and cancels unstarted checks on `--fail-fast` while letting running steps finish.
  - `build/validate/summary.json` (schema version `1`) adds `concurrency`, `request.concurrency`, `request.max_builds`, per-check `concurrency`, and per-step `kind`, `started_at`, `finished_at` ([JSON report](../../../docs/development.md#json-report-schema-version-1)).
- **Measured effect:**
  - `--max-builds` benchmark on a warm 8-check build subset (`native`, `installer`, `deb`, `ros-deb`, `fw`, `fw-nolog`, `fw-hil-app`, `fw-package`): `serial` **`221.86 s`**, `builds --max-builds 2` **`118.13 s`** (**-46.8%**), `builds --max-builds 3` **`106.53 s`** (-9.8% vs `2` with `15–30%` slower individual builds; `2` kept as default to preserve CPU headroom for concurrent test steps).
  - Full local validation across `16` of `17` checks (`--skip guide --force`, `0` warnings): `serial` **`1784.08 s`** (`29.7 min`) vs two consecutive `builds` runs at **`1149.07 s`** (**-35.6%**) and **`938.70 s`** (**-47.4%**), each with `0` overlapping `test` steps (`24` test steps) and `19` overlapping `build` steps (`27` build steps).
  - `python tools/version.py --check` passed and all `112` unit tests in `tools/tests/test_validate.py` passed on Windows (`49.989 s`) and WSL Linux (`5.113 s`).
  - PR [#192](https://github.com/taruntom1/drivelink_v2/pull/192) CI run (`47679805289`) passed all `21` selected `amd64` jobs (`images-build`/`images` skipped) after rerunning two unrelated transient `Host Windows tests (Qt MinGW 13.1)` flakes (`host-integration` `vdev` `cli('save')` timeout on attempt 1, `gui-monitor` `MonitorTests::commandOperations()` exception on attempt 2; passed on attempt 3 in `845.0 s`).
- **Known limits:**
  - Locally on this Windows PC, `guide` was skipped because `node`/`npm` are not installed (`guide-preview` passed in CI in `52 s`).
  - Under WSL2 (`ctest --parallel 4`), `BackendTests::firmwareUpdateAbortAndLostReboot()` hit one transient 20 s timeout during an earlier second `builds` attempt (while running solo after `ros-deb` finished) before passing twice in a row in Run A and Run B.
- **Deviations from the design:**
  - `Check.locks` also adds `linux-deps` (shared WSL `DRIVELINK_DEPS_CACHE`) and `docker-ros-jazzy` (shared `drivelink-ros-jazzy` Docker volume) alongside `firmware/build` so concurrent CMake `FetchContent_MakeAvailable` configures cannot race on shared `*-subbuild` state ([design §8.1](design.md#81-concurrency-levels)).
  - `steps` entries in `summary.json` also record UTC `started_at` and `finished_at` alongside `title`, `kind`, and `duration_seconds` ([design §8.3](design.md#83-report)).
  - `firmware/CLAUDE.md` needed no edit because its build traps already delegate to `docs/development.md`.

### Pre-promotion review fixes ([#194](https://github.com/taruntom1/drivelink_v2/pull/194))

- **Summary:**
  - **High (H1–H2):** Added producer artifact digest tracking and cross-worktree/stale-artifact producer re-planning in `tools/validate.py`; failed `changes` on non-404 GHCR lookup errors (with anonymous fallback on 401/403), restricted GHCR pushes to non-tag `push` / `workflow_dispatch` / `schedule` with tag-overwrite refusal, added PR stock image fallback, and switched `refs/tags/v*` release builds to `--stock`.
  - **Medium (M1–M6) & concurrency:** Added `tools/setup_windows.py` to Windows inputs (`host-win`/`installer`), `tools/apt_repo.py` and `tools/package_fw.py` to `guide-preview`, selected-arch scoping, monthly UTC `YYYY-MM` epoch + `schedule` refresh, split staged smoke tests into `test` steps (`package_win.py`, `package_linux.py`, `validate.py`), restored `NOT WIN32` ccache fallback guard in `host/superbuild/CMakeLists.txt`, and added the `win-deps` lock for `DRIVELINK_DEPS_CACHE`.
  - **Low (L1–L6) & ROS fix:** Verified `log_sha256` on shared-pass reuse, aligned scheduled `--fail-fast` with `serial`, added Windows `_replace_atomic()` retries and resilient state/worker error handling, gated `labeled` PR restarts on `ci:full` and guarded `always()` downstream jobs on `needs.changes.result == 'success'`, verified exact agent/vdev versions via CTest `ENVIRONMENT`, added `ros` to `release.needs`/`release.if`, and seeded ros2_control state interfaces from activation's first sample in `DriveLinkSystem::on_activate()`.
- **Measured effect:**
  - All `361` unit tests in `tools/tests` passed on both Windows and WSL Linux, `python tools/version.py --check` passed, `python tools/validate.py --only ros --force` passed (`175` tests, `0` warnings), and all `21` selected PR CI jobs on [#194](https://github.com/taruntom1/drivelink_v2/pull/194) passed before merging into `ci-performance`.
