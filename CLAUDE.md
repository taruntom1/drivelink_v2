# Repository rules

DriveLink is an ESP32-S3 motion stack with a self-describing device and generic
host. Read the [hardware checklist](plans/hardware-checklist.md) when the task
depends on bench state or deferred hardware checks. For work on the Pages
website, see the [guide rules](guide/CLAUDE.md).

## Read for the task

Before editing a file, read each `CLAUDE.md` along the directory path from
the repository root through the file's containing directory.

| Area | Rules / reference |
|---|---|
| Firmware | [firmware/CLAUDE.md](firmware/CLAUDE.md), [ESP32-S3 startup rules](firmware/targets/esp32s3/main/CLAUDE.md) |
| Host | [host/CLAUDE.md](host/CLAUDE.md), [build and usage](host/README.md) |
| Shared wire library | [protocol/CLAUDE.md](protocol/CLAUDE.md) |
| Aux controller firmware | [aux_controller/CLAUDE.md](aux_controller/CLAUDE.md), [common README](aux_controller/common/README.md) |
| Definitions / generator | [docs/protocol/definitions.md](docs/protocol/definitions.md) |
| New module type | [docs/adding-a-module.md](docs/adding-a-module.md) |
| Build, validation, bench commands | [docs/development.md](docs/development.md) |
| HIL automation (bench harness, runner, fixture) | [status](plans/hil_automation/status.md), [design](plans/hil_automation/design.md), [roadmap](plans/hil_automation/roadmap.md) |
| Multi-controller support (more main MCUs, STM32H723 first) | [status](plans/multi_controller/status.md), [design](plans/multi_controller/design.md), [roadmap](plans/multi_controller/roadmap.md), [decisions](plans/multi_controller/decisions.md) |

## Cross-area constraints

- No wire backward compatibility. Wire changes bump the affected version and
  update firmware, host and `docs/protocol/` in the same change.
- Edit `protocol/defs/` or the generator, run `python tools/gen/gen.py`, and
  commit generated headers/docs. Never hand-edit generated outputs.
- One version for the repo: the root `VERSION` (firmware, host, `package.xml`,
  installer, `.deb`); `tools/version.py --check` enforces it.
- Poll long-running checks only when they are expected to emit progress logs.
  Wait at least seven minutes between polls. For checks that only report
  completion, wait for the result.
- **CI is the PR gate** ([checks before a PR](docs/development.md#checks-before-a-pr)):
  - On every pull request, CI runs only the jobs whose inputs its changes
    touch (`tools/validate.py --affected`), in their `amd64` cells, with
    zero-warning builds. A skipped job counts as passing.
  - The `ci:full` label runs every job on both architectures. Add it only
    when a full run is needed.
  - Pushes to `main`, `v*` tags and `workflow_dispatch` run every job on both
    architectures (see
    [CI](docs/development.md#ci-githubworkflowsciyml-and-githubworkflowsdocsyml)).
  - Every selected job must pass before a PR is merged.
- **Local checks are for iterating**, not a second gate:
  - `--only` the check closest to the change (for example,
    `python tools/validate.py --only guide`), and `quick` before pushing.
  - Run a new or changed check once locally on Windows, because CI runs only
    its own runners.
  - Run the bare-board checks locally if firmware behavior on the device
    changes.
  - No local `full`.
  - Name in the PR what ran locally and what is left to CI.
  Update affected API/Kconfig READMEs in the same PR;
  new components need a README. Pure-logic changes need native tests.

- Do not restore retired legacy managers/handlers (`motor_manager`, `imu_bmo_055`,
  `time_sync`) or reuse their diagnostic IDs; history is at `legacy-final`.
- Ask before changing the wire protocol or a safety rule.

## Long-running jobs

- Prefer a completion notification or one background waiter that returns
  when the job exits. Resume from that result. If polling is the only option,
  poll in a single background loop at long intervals. Keep tokens and
  progress updates for meaningful changes, failures, completion, or a
  decision the user needs to make.

## Hardware checks

- Follow the [bench instructions](docs/bench.md) for bare-board checks. A PR runs
  the ones for the affected area when firmware behavior on the device changes
  (not for comments, docs or a new descriptor hash alone). Ask before driving
  output pins and restore the configuration. The A3 runner has standing
  approval only for GPIOs explicitly declared unconnected in its inventory,
  with the shared lock held, the matching board clean and disarmed, and an
  unloaded bench with motor and driver supply off. Direct tests still ask
  per run. Wired harnesses need Phase C qualification. If the
  port is missing or the board is unresponsive, stop hardware-dependent work,
  report the blocker and pending checks, and continue independent work. A
  missing board, motor or sensor does not block a PR: the check becomes deferred.
- Keep deferred checks and pass criteria in the [hardware checklist](plans/hardware-checklist.md).
  Log actual runs in [the hardware log](plans/hardware-log.md).
