# Build, validation and CI performance — Design

Status: agreed with the user on 2026-12-06, after measuring the current CI
runs and the local `tools/validate.py` runs. Nothing is implemented yet. The
[implementation plan](implementation.md) lists the phases, and
[status.md](status.md) tracks them.

Scope: **infrastructure only**. This work changes how things are built,
cached, selected and scheduled. Test code and test coverage do not change.
No wire protocol, safety rule or firmware behaviour on the device changes.

---

## 1. Problem and goals

Work slows down because builds and checks are slow, not because there are
many of them. Both CI and local validation matter **equally**, and every
part of the pipeline counts, not only the critical path.

Goals:

- **Shorter PR CI wall clock**, from 15–18 min to about 7–9 min.
- **Fewer job-minutes per PR**, from about 80 to about 35 for a host change.
  A plans-only or docs-only PR should take 1–2 min.
- **Fast local validation**:
  - an unchanged build recompiles almost nothing;
  - a new worktree reuses compiled objects and passed checks;
  - a `full` run overlaps builds that don't depend on each other.
- **The same gate.** Every push to `main` and every tag still runs every job
  on every architecture. Warnings still fail builds, and tag builds still
  build from clean.

### 1.1 What was measured

**CI: one full run on `main`** (29 jobs, 80 job-minutes, 15–18 min wall clock)

| Category | Job-min | Notes |
|---|---|---|
| Real work | 59 | Host Windows tests 17, Host Linux 7.8, Windows installer 5.3, ROS ×2 ~7, Linux packages ×4 ~7, IDF ×4 ~5 |
| Toolchain setup | 9.7 | apt bootstrap of git and `setup_linux.sh <profile>` in every Linux job; `windows-qt` |
| Container pulls | 8.1 | `espressif/idf` takes ~1.3 min ×4; ROS and Ubuntu images |
| Checkout / runner | 2.7 | |
| Artifacts | 1.0 | |

- **Critical path:** Host Windows tests. `host-win` takes 1027 s. About 13 min
  of that compiles 345 objects cold on 4 cores, and ctest takes 142 s
  (`gui-backend` 103 s, `gui-tune` 72 s). `host-integration` takes 80 s and
  runs alone.
- **No compiler cache in any job.** The only cache is the Qt kit
  (`.github/actions/windows-qt`).
- **Duplicate builds.** The `fw` job and `firmware-package` build the same
  firmware.
- **The full package chain runs on every PR**: 17 jobs, half of them on
  arm64. `main` has no path filter, so a plans-only PR runs all 29 jobs.
- **No job-level timeouts** apart from two Windows steps.

**Local** (`tools/validate.py`, 16 CPUs)

- **`host-win` takes 6.5–7.7 min even when warm.** About 85 objects recompile
  after every commit, and ctest (`--parallel 2`) takes 139 s plus 85 s.
- **Version stamps are compile definitions.** They change with every commit
  and with the `.dirty` flag:
  - `host/agent/CMakeLists.txt:9`: `DRIVELINK_AGENT_VERSION`, PUBLIC, so it
    reaches every agent source and `agent_tests`.
  - `host/vdev/CMakeLists.txt:57`: `DRIVELINK_BUILD_ID` (git sha) and
    `DRIVELINK_VDEV_VERSION`.

  Every commit recompiles those targets, and they would defeat a compiler
  cache.
- **Windows host builds skip ccache** (`host/superbuild/CMakeLists.txt:13`,
  `NOT WIN32`). A new worktree compiles 345 objects cold.
- **Linux builds are uncached, locally and in CI.** The docs say WSL and Linux
  builds "enable ccache when installed", but nothing installs it.
  `setup_linux.sh` has no ccache; only `tools/ros.Dockerfile` installs it. The
  WSL distro has no `ccache`, and `~/.cache/drivelink/ccache` doesn't exist.
  `host-linux`, `agent`, `deb` and `ros` therefore start from scratch in every
  new worktree. Only the FetchContent cache works (`deps-*`, 47 MB).
- **The native test projects** never set a compiler launcher.
- **`gen` takes 40–58 s**, of which `tools/tests` (279 tests) takes 46 s. This
  is test runtime, so it is out of scope.
- **Every check runs strictly one at a time.**
- **Passes stay in their worktree.** Each worktree has its own
  `build/validate/state.json`, so a new worktree reruns everything.
- **Fine as it is:** fingerprinting (0.1–1.7 s per check), the WSL probe
  (0.3 s) and the `pass (unchanged)` skip.

## 2. Decisions

| Topic | Decision |
|---|---|
| Priority | CI and local equally, across the whole pipeline |
| Test runtime | Out of scope; infrastructure only |
| Version stamps | One generated source file per target (§4) |
| Compiler cache | ccache in every environment; CI keeps it with `actions/cache` (§5) |
| Windows ccache | A pinned upstream release (version + SHA256), found by explicit path, never from `PATH` |
| CI cache saving | Only pushes save, to `main` and, during this work, to `ci-performance`; PRs restore |
| Job setup | Prebuilt CI images on GHCR, built from `setup_linux.sh` profiles (§6) |
| PR scope | `--affected` path filter for **every** PR, permanently; pushes and tags run everything (§7) |
| Architecture matrix | PRs run amd64 cells; arm64 runs on pushes, tags and PRs labelled `ci:full` |
| Job consolidation | Drop the `fw` CI job: `firmware-package` is the zero-warning firmware build |
| Local concurrency | Three levels: `serial`, `builds` (parallel builds, serial tests), `full` (§8) |
| Local results | Passes shared across worktrees, keyed by input fingerprint |
| Branch model | One PR per phase into `ci-performance`, then one PR of `ci-performance` into `main` |
| aux_controller | Its promote PR keeps main's filter instead of deleting it |

Raised but not chosen this round:
- folding the `agent` job into `host-linux-tests`;
- one IDF job for every firmware build;
- one guide build shared by `docs.yml` and CI on PRs;
- caching apt archives instead of prebuilt images;
- changes to test runtime.

## 3. Overview

```
            local (validate.py)                        CI (ci.yml)
  ┌─────────────────────────────────────┐  ┌──────────────────────────────────────┐
  │ §8 scheduler: serial|builds|full     │  │ §7 changes: --affected → jobs, cells │
  │ §8 shared passes (git common dir)    │  │ §6 prebuilt images (GHCR)            │
  │ §5 ccache env for every CMake check  │  │ §5 ccache + FetchContent caches      │
  └─────────────────────────────────────┘  └──────────────────────────────────────┘
                     \                           /
                      §4 stable version stamps: a commit-only change
                         recompiles one TU per target, so caches hit
```

§4 comes first, because a cache keyed on compile flags that change with every
commit never hits.

## 4. Builds that stay incremental

- **Agent:** `DRIVELINK_AGENT_VERSION` becomes a generated `agent_version.cpp`,
  written with `file(CONFIGURE)` so its content only changes when the version
  does. It defines `drivelink::agent::buildVersion()`, declared in a small
  header. `agent/src/agent.cpp:1686` and `agent/src/main.cpp:18` call it, and
  the PUBLIC define is removed.
- **vdev:** `DRIVELINK_BUILD_ID` and `DRIVELINK_VDEV_VERSION` become a generated
  `vdev_build_info.cpp` in the same way. They are used in
  `vdev/src/main.cpp:422,1153,1155`.
- **GUI:** `drivelink_version.hpp` is already written with `file(CONFIGURE)`, and
  only `app_settings.cpp` includes it. It stays as it is.
- **Audit:**
  1. Configure and build.
  2. Make an empty commit.
  3. Configure again.
  4. Run `ninja -d explain -n` in the `windows-mingw` and `linux` builds.

  Only the version TUs and the links that depend on them may be dirty. Every
  other per-commit cause found this way is fixed in the same phase.
- **Unchanged:** the values the CLI, the agent and vdev report, the wire format,
  `tools/version.py` and its rules, and `DRIVELINK_VERSION_FULL` from the
  environment.

## 5. Compiler cache

### 5.1 Coverage by build environment

| Environment | Today | Design |
|---|---|---|
| Windows MinGW (`host-win`, `installer`) | none | the pinned ccache; local `CCACHE_DIR` shared across worktrees |
| Windows UCRT64 (`native`) | none | the same pinned ccache |
| Windows IDF (`fw*`, `fw-package`) | ccache from the IDF export | unchanged |
| WSL (`host-linux`, `agent`, `deb`, `ros`) | none: not installed | `ccache` in `setup_linux.sh base`; the shared `~/.cache/drivelink/ccache` (`wsl_cache_env`) starts working |
| Local Docker (`ros-jazzy`, `ros-deb`, `ros-deb-install`) | ccache in the image, cache volumes | unchanged |
| CI Linux containers | none | ccache from the prebuilt image (§6) or `setup_linux.sh base`; `.github/actions/ccache` restores and saves |
| CI IDF containers | none (the image has ccache, but it is neither enabled nor kept) | `IDF_CCACHE_ENABLE=1` and the same action |
| CI Windows | none | the pinned ccache and the same action |
| FetchContent | local WSL and Docker only | CI caches `DRIVELINK_DEPS_CACHE`, keyed by `deps_cache_key()`; native Linux `plan_host`/`plan_agent` pass it too |

### 5.2 How it is switched on

- **One place.** `validate.py` puts `CMAKE_C_COMPILER_LAUNCHER` and
  `CMAKE_CXX_COMPILER_LAUNCHER` in the step environment of every CMake check,
  on every OS, whenever it finds its ccache. CMake reads them at the first
  configure.
- **By hand.** The superbuild's `find_program` fallback stays for builds run
  by hand. It drops `NOT WIN32`, and a launcher that is already defined wins.
  `ros_check.sh` and `package_ros.py` already pass a launcher.
- **Settings in every environment:**
  - `CCACHE_BASEDIR` is the checkout (inside WSL, `~/.cache/drivelink/<worktree>/`,
    which contains both a `src` symlink to the Windows checkout and the
    Linux-filesystem build directory so relative paths match across worktrees).
  - `CCACHE_NOHASHDIR=1`.
  - `CCACHE_COMPILERCHECK=content`.
  - Compression stays on (the default).
  - `CCACHE_MAXSIZE` is 5 G locally and 400–800 M per CI job, set from a
    measured `ccache -s`.
- **Pinned Windows ccache.** The version and SHA256 are constants in
  `validate.py`. `tools/setup_windows.py ccache` downloads the release zip,
  checks it, and unpacks it to `%LOCALAPPDATA%/drivelink/tools/ccache-<ver>/`.
  CI uses the same script. `validate.py` looks only at that path. Strawberry's
  ccache on `PATH` is never used.
- **No ccache is not a failure.** A check still runs without it, and the report
  says `ccache: off`.
- **Warnings.** ccache replays a cached compile's warnings, so the warning
  scan still sees them. The rule "after a run with warnings, delete the build
  directory" stays.
- **Debug and Release** cannot share objects. Each CI job and matrix cell has
  its own cache.

### 5.3 CI cache action and budget

- **`.github/actions/ccache`** is a composite action. It:
  - installs ccache where it is missing (Windows);
  - exports the settings above;
  - restores with `actions/cache/restore` and the key
    `ccache-<job>-<os>-<arch>-<toolchain-hash>-<run_id>`, falling back to the
    same prefix;
  - prints `ccache -s`.
- **Saving.** The job's last step is `actions/cache/save`, and it runs only on
  a push to `main`, or to `ci-performance` while this work is in progress.
  GitHub lets a run restore caches from its own branch, the PR's base branch
  and the default branch. PRs therefore get warm caches without writing any,
  and cannot evict each other.
- **Budget.** About 18 cached jobs and cells at ≤ 500 MB each come to about
  9 GB, close to the repository's 10 GB limit.
  - The CI cache phase measures the real sizes first.
  - If the total doesn't fit, the arm64 cells (push-only) get smaller caps or
    no cache.

## 6. Prebuilt CI images

- **Images.** `tools/ci.Dockerfile` is `ubuntu:<release>` plus
  `setup_linux.sh <profile>`. The ROS profiles reuse `tools/ros.Dockerfile`.
  Tags are `ghcr.io/<owner>/drivelink-ci:<profile>-<base>-<hash>`, where
  `<hash>` covers `setup_linux.sh` and the Dockerfile.
- **Building them.**
  - The `changes` job computes the tags.
  - An `images` job (with `packages: write`) builds and pushes only the tags
    missing on GHCR. A PR that changes `setup_linux.sh` therefore builds its own
    images before the jobs use them.
  - Jobs read `container: ${{ needs.changes.outputs.image-<profile> }}`.
- **Profiles:**
  - `base`: native-tests, apt-repo
  - `host`: host-linux-tests, linux-package 26.04
  - `agent`: agent, linux-package 24.04
  - `ros` (lyrical and jazzy): ros
  - `ros-deb` (lyrical and jazzy): ros-deb
  - `guide`: kept on stock `ubuntu-24.04` (`setup_linux.sh guide` takes <1 s with Node cached, faster than a container pull; §11)
- **Clean systems stay clean.** `linux-install`, `apt-install` and the release
  jobs keep their stock images, because there a clean system is the test. The
  IDF jobs keep `espressif/idf`.
- **One package list.** A job using an image runs
  `setup_linux.sh --check <profile>`, so a stale image fails loudly. `ci.yml`
  keeps no package list of its own.
- **Visibility.** The packages are public, as the repository is, so pulls need
  no credentials.

## 7. CI job selection

- **The path filter for every PR.** The `changes` job, `validate.py --affected`,
  `CI_JOBS`, `SELECTS_ALL` and `check_pathspec` come from `aux_controller`.
  There, Phase 0 built them as a temporary filter.
  - Here they become permanent, and every `pull_request` runs
    `--affected <base sha>`.
  - Pushes, tags and `workflow_dispatch` select every job.
  - A change under `.github/` or to `validate.py` selects everything, and so
    does a git error.
- **Architecture cells.**
  - `--affected` also emits `matrices` for `linux-package`, `linux-install`,
    `ros-deb` and `apt-install`. Each job reads its cells with
    `matrix: ${{ fromJSON(...) }}`.
  - PRs get the amd64 cells. Pushes, tags and PRs labelled `ci:full` get every
    cell.
  - `pull_request` gets `types: [opened, synchronize, reopened, labeled]`.
  - `apt-repo --complete` takes the expected architectures.
- **No `fw` CI job.** The firmware matrix keeps `fw-nolog` and `fw-hil-app`, and
  `firmware-package` is the zero-warning firmware build. The `fw` check stays in
  `validate.py` for local iteration.
- **Timeouts.** Every job gets `timeout-minutes` of about 3× its measured time.
- **Visible timings.** `validate.py` appends a per-check, per-step timing table
  to `$GITHUB_STEP_SUMMARY`.

## 8. Local validation

### 8.1 Concurrency levels

- **`--concurrency {serial,builds,full}`.** The default is `builds` locally and
  `serial` when `CI` is set.
  - `serial`: today's behaviour.
  - `builds`: checks run in worker threads. Build steps of different checks
    overlap, while test steps take a global lock and never overlap.
  - `full`: test steps overlap too. It is opt-in, for fast iteration.
- **Step kinds.** `Step.kind` is `build` or `test`, and the default is `test`,
  so that is the safe choice. Configure, build, `idf.py build`, Bloom, package
  and image steps are `build`.
- **`Check.after`** orders checks: `apt-repo` waits for `deb`, and
  `ros-deb-install` waits for `deb` and `ros-deb`.
- **`Check.locks`** names build directories or shared caches that checks
  share: `fw` and `fw-package` share `firmware/build`; the WSL checks
  (`host-linux`, `agent`, `deb`, `ros`) share `linux-deps` (the shared
  `DRIVELINK_DEPS_CACHE` FetchContent directory); and `ros-jazzy` and
  `ros-deb-install` share `docker-ros-jazzy` (the `drivelink-ros-jazzy` Docker
  cache volume).
- **Load.** `--max-builds N` (default 2) sets how many build steps run at
  once, each with `--jobs`. An IDF build counts as one slot.
- **Output.**
  - Result lines print as checks finish.
  - Logs stay per check, and `-v` prefixes each line with `[check]`.
  - `summary.txt` and `summary.json` keep `CHECKS` order.
  - Writes to the state and report files take a lock.
- **`--fail-fast`** cancels checks that haven't started and lets running steps
  finish.

### 8.2 Shared passes

- **Where passes live.** In
  `$(git rev-parse --git-common-dir)/drivelink-validate/passes.json`, keyed by
  check name and input fingerprint. Writes are atomic and take a lock.
- **What stays per worktree.** `state.json` keeps the per-worktree data: the
  `warned` flag and the build directory.
- **Reuse.** A matching pass from any worktree reports as `reused`. Its
  `execution.source` names the worktree and revision it came from.
- **Unchanged rules.** `--force` still forces a run, and a toolchain change
  still needs `--force`.

### 8.3 Report

- **New fields.** Each check gets
  `steps: [{title, kind, started_at, finished_at, duration_seconds}]`, plus
  top-level/request/per-check `concurrency`, `request.max_builds`, and `ccache`.
  The fields are additive, so the report stays at schema 1, and
  `docs/development.md` describes them.
- **Docs.** "One build at a time" (in "Build traps" and "Validation") becomes
  the three levels.

## 9. Expected effect

These are estimates. Each phase measures its own effect and records it in
[status.md](status.md).

- **PR CI wall clock:** from ~15–18 min to ~7–9 min with a warm cache. The
  Windows compile drops from ~13 min to ~2–3 min, which leaves its tests
  (~4 min) as the floor.
- **Job-minutes for a host PR:** from ~80 to ~35, through ccache, removed setup
  steps, amd64-only packages and no `fw` job.
- **Plans-only or docs-only PR:** ~1–2 min.
- **Local:**
  - a no-op `host-win` rebuild recompiles a few objects instead of ~85;
  - a new worktree reuses passes and the ccache objects of every toolchain;
  - a `full` run overlaps the IDF, WSL, Docker and MinGW builds.

## 10. Testing

- **Pure-logic tests** in `tools/tests`:
  - `--affected` and its matrices;
  - `CI_JOBS` against `ci.yml`;
  - the scheduler (with fake steps: tests never overlap in `builds`, the
    `after` and `locks` rules hold, fail-fast works, output order is stable);
  - shared passes;
  - ccache environment set-up;
  - step timings.
- **Build checks:**
  - `ninja -d explain` shows no rebuild after a commit-only change;
  - a second fresh worktree shows ccache hits for MinGW, UCRT64 and WSL.
- **CI checks:**
  - a plans-only PR runs only `changes`;
  - a host-only PR skips the firmware jobs and arm64 cells;
  - `ci:full` adds arm64;
  - pushes save caches and images, and the next run shows hit rates.
- **Before each PR:** `python tools/validate.py full`, because checks,
  toolchains or CI change.

## 11. Open points

- The real ccache size of each job, and whether arm64 caches fit the budget
  (Phase 4).
- The pinned ccache version and its hash, picked from the current upstream
  release when Phase 2 starts.
- Whether the bigger `host` image pulls faster than `setup_linux.sh host`
  installs. Phase 5 measures it and keeps the stock image plus setup for any
  profile where the image is slower (`guide-preview` stays on stock `ubuntu-24.04`
  because `setup_linux.sh guide` takes `<1 s` without a container pull).
- The `--max-builds` default, measured on this 16-CPU PC in Phase 7: kept at
  `2` (`118.13 s` vs `221.86 s` `serial` on an 8-check build subset; `--max-builds 3`
  reached `106.53 s` with `15–30%` longer individual builds and less CPU headroom
  for concurrent test steps).
