# Auxiliary controller — Status

[Design](design.md) · [Implementation plan](implementation.md). Feature branch
`aux_controller`; each phase is a PR from `aux_controller-phase-<N>`.

States: planned, in progress, in review, merged. A phase split into
sub-phases gets one row per sub-phase (`3a`, `3b`, …) in place of its own.

| Phase | Scope | State | PR |
|---|---|---|---|
| 0 | Path-filtered CI for aux PRs | merged | [#151](https://github.com/taruntom1/drivelink_v2/pull/151) |
| 1 | Link protocol library | merged | [#152](https://github.com/taruntom1/drivelink_v2/pull/152) |
| 2 | Transport spike (SPI and I2C) | in progress | |
| 3 | Core hook and shared logic | planned | |
| 4 | Aux firmware common | planned | |
| 5 | DriveLink buses, node and aux raw-I/O types | planned | |
| 6 | ESP32-S3 aux target | planned | |
| 7 | Two-devkit HIL (first bring-up) | planned | |
| 8 | Closed-loop motor | planned | |
| 9 | STM32F411 target | planned | |
| 10 | Aux bootloader and updates (the next core version) | planned | |
| 11 | ROM recovery | planned | |
| Promote | `aux_controller` → `main` | planned | |

## Handoffs

One short note per finished phase or sub-phase: what later phases can now
use (with links to the component READMEs that define it), known limits, and
deviations from the design. See Continuity in the
[implementation plan](implementation.md#continuity).

**Phase 0 (CI filter).** A PR into `aux_controller` runs only the CI jobs
whose checks its commits touch, plus the jobs those need; everything else
runs every job. `python tools/validate.py --affected origin/aux_controller`
shows the selection locally (committed changes only). How it works:
[docs/development.md, CI](../../docs/development.md#ci-githubworkflowsciyml).
A phase that adds a check or CI job (4, 6, 9) lists the job and its checks
in `CI_JOBS` in `tools/validate.py`, and a new job gets `needs: changes` and
the `if:` gate; `CiJobsTest` fails until the table and `ci.yml` agree.
Limits: a change under `.github/` or to `tools/validate.py` selects
everything, and a matrix job runs whole. No deviation from the design.

**Phase 1 (link library).** The aux link v1 is in `protocol/` as
`drivelink::protocol::aux_link`, part of `drivelink::protocol`: frame codec,
channel model and layouts, cyclic command and state codecs with the
empty-image fallback and `armGenNewer()`, 32-byte mailbox frames with a
`MailboxEndpoint` that keeps a window of two fragments, and the HELLO,
CONFIGURE, START, COUNTERS, REJECTED and UNSUPPORTED bodies with the request
stall and attempt constants. The contract is [docs/protocol/aux-link.md](../../docs/protocol/aux-link.md);
the source map is in the [protocol README](../../protocol/README.md). Limits:
16 channels per aux, 48 pins with 4 capabilities each in HELLO, messages up
to 1024 bytes, one mailbox message in flight per direction. No timing, retry
or watchdog logic: the session state machines are Phases 4 and 5. Deviations
from the design, all now in design §5.2–5.6: HELLO is requested by DriveLink
(the aux never pushes); an empty image is a one-time session transition; a
new-session flag (cleared when a reply's SEQ echoes it) resets the aux's
mailbox streams; the mailbox exchange is announced one tick ahead; the
watchdog trip latches until a newer arm generation; REJECTED and the request
timeout are defined; `sample_offset_us` is from the previous cyclic
exchange. These came from the PR #152 review (Phase 1 section of the plan,
"Review decisions").

## Notes for later phases

- Nothing in the repo may be named `aux` (with or without an extension):
  Windows reserves the name and Git for Windows refuses the path.
- 2026-12-02: the plan was redone for the transport-agnostic design (SPI and
  I2C built and tested together) and closed-loop aux motors. Every phase is
  still planned; nothing from the old SPI-only plan was implemented.
- Phases 5 and 8: ROS `mapping.cpp` finds controllers by item name
  (checked 2026-12-02); only the GUI gallery sample and tests name
  `controller.cascade_pid`. The Tune page needs more than names: it picks
  controllers by `testgen`-flagged inputs and groups `tune`-flagged gains by
  name prefix, and identify needs `<prefix>.kp/.ki` and signal units, so
  Phase 8 copies flags, units and ranges too. The CLI motor smoke's
  `--modules real` names `actuator.pwm_dir` and `feedback.quadrature`
  (host/README.md). Re-check all of these when the types land.
- The promote PR removes Phase 0's CI filter: see the Promote scope, which
  Phase 0 updated to name everything it added.
- Phase 0's own PR changes `.github/` and validate.py, so its CI ran every
  job. Phase 1's PR #152 was the first filtered run: a `protocol/` change
  selected every job but `guide-preview`, which showed skipped.
- Phase 0's local gate: the three Docker checks (`ros-jazzy`, `ros-deb`,
  `ros-deb-install`) could not run (Docker not running) and were left to CI.
  The guide check needs `build/guide-venv` in each worktree
  (docs/development.md, "Build and preview the user guide").
- Phase 9 must route the F411's link on the ROM bootloader's pins for each bus
  (AN2606), or Phase 11 can't recover it.
- Phase 1 edited the Phase 2 scope (the one-tick-ahead mailbox back to back
  on both buses, `sample_offset_us`), the Phase 4 scope (the one-time
  empty-image rule, the new-session stream reset, the latched watchdog, the
  sequence rule, REJECTED) and the Phase 5 scope (the session transitions,
  the new-session flag, request retries, REJECTED, the sequence rule, the
  stack budget).
- Phases 2 and 5: with the window of two a mailbox message moves one 21-byte
  fragment per mailbox exchange. A full HELLO (949 bytes, 46 fragments) takes
  about 48 mailbox exchanges: ~50 ms at 1 kHz, ~0.5 s on I2C at 100 Hz. The
  spike should check whether that is acceptable at bring-up.
- Phase 2: the encoder `sample_offset_us` is from the start of the previous
  cyclic exchange (mailbox exchanges between don't count); the spike
  measures how well each transport's exchange-start event serves it, and
  whether the one-tick-ahead mailbox exchange can follow a cyclic one back to
  back on each bus (design §5.4 has the fallback).
- 2026-12-03, review follow-up PR (no phase): the PR #150 review decisions,
  decided with the user one by one, are in design.md and the scopes of
  Phases 2–11 and Promote. Safety rules changed (asked first): `LinkLost`
  clears once disarmed; a watchdog trip latches every motor until a newer
  arm generation; paused actions are refused while armed on loops with a
  `link.aux` node; `timeout_ms` is capped at 1000 ms. Moved work: the core
  emergency-stop flag (Phase 3, set in Phase 8); the shared I2C port pool and
  the paused-action rule (Phase 5, with issue
  [#153](https://github.com/taruntom1/drivelink_v2/issues/153) to move the
  IMU onto `bus.i2c` later); two aux on one I2C bus (Phase 7 to Phase 9). The
  closed-loop type drops the feedback interface (an open point now). CI: a
  push to `aux_controller` runs every job, and `CiJob.inputs` covers the
  `linux-install` smoke scripts. The `.agents` skill is a stub, not a
  symlink. Phases 8, 9 and 11 can't defer their bench checks; Phase 10 can.
- Core version (user decision, 2026-12-03): the feature branch bumps the core
  version once, in Phase 10, to the next number at that time; Phase 11
  changes the same unreleased family without another bump.
