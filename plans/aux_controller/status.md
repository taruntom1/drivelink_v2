# Auxiliary controller — Status

[Design](design.md) · [Implementation plan](implementation.md). Feature branch
`aux_controller`; each phase is a PR from `aux_controller-phase-<N>`.

States: planned, in progress, in review, merged. A phase split into
sub-phases gets one row per sub-phase (`3a`, `3b`, …) in place of its own.

| Phase | Scope | State | PR |
|---|---|---|---|
| 0 | Path-filtered CI for aux PRs | merged | [#151](https://github.com/taruntom1/drivelink_v2/pull/151) |
| 1 | Link protocol library | in review | [#152](https://github.com/taruntom1/drivelink_v2/pull/152) |
| 2 | Transport spike (SPI and I2C) | planned | |
| 3 | Core hook and shared logic | planned | |
| 4 | Aux firmware common | planned | |
| 5 | DriveLink buses, node and aux raw-I/O types | planned | |
| 6 | ESP32-S3 aux target | planned | |
| 7 | Two-devkit HIL (first bring-up) | planned | |
| 8 | Closed-loop motor | planned | |
| 9 | STM32F411 target | planned | |
| 10 | Aux bootloader and updates (core v13) | planned | |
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
empty-image fallback, 32-byte mailbox frames with a stop-and-wait
`MailboxEndpoint`, and the HELLO, CONFIGURE, START, COUNTERS and UNSUPPORTED
bodies. The contract is [docs/protocol/aux-link.md](../../docs/protocol/aux-link.md);
the source map is in the [protocol README](../../protocol/README.md). Limits:
16 channels per aux, 48 pins with 4 capabilities each in HELLO, messages up
to 1024 bytes, one mailbox message in flight per direction. No timing, retry
or watchdog logic: the session state machines are Phases 4 and 5. Deviation
from the design: HELLO is requested by DriveLink (the aux never pushes), and
a side that decodes only the empty image restarts the session (design §5.3–5.5
updated).

## Notes for later phases

- Nothing in the repo may be named `aux` (with or without an extension):
  Windows reserves the name and Git for Windows refuses the path.
- 2026-12-02: the plan was redone for the transport-agnostic design (SPI and
  I2C built and tested together) and closed-loop aux motors. Every phase is
  still planned; nothing from the old SPI-only plan was implemented.
- Phases 5 and 8: the Tune page backend and ROS `mapping.cpp` find
  controllers by item name (checked 2026-12-02); only the GUI gallery sample
  and tests name `controller.cascade_pid`. Re-check when the types land.
- The promote PR removes Phase 0's CI filter: see the Promote scope, which
  Phase 0 updated to name everything it added.
- Phase 0's own PR changes `.github/` and validate.py, so its CI ran every
  job. Phase 1's PR is the first filtered run: check that the `changes` job
  log lists the expected checks and that the unselected jobs show skipped.
- Phase 0's local gate: the three Docker checks (`ros-jazzy`, `ros-deb`,
  `ros-deb-install`) could not run (Docker not running) and were left to CI.
  The guide check needs `build/guide-venv` in each worktree
  (docs/development.md, "Build and preview the user guide").
- Phase 9 must route the F411's link on the ROM bootloader's pins for each bus
  (AN2606), or Phase 11 can't recover it.
- Phase 1 edited the Phase 4 scope (the empty-image rule: an aux that decodes
  an empty command drops its config, outputs off, and answers empty) and the
  Phase 5 scope (the node restarts the session on a new session id,
  "unconfigured" or an empty reply, and retries a request whose response
  doesn't come).
- Phases 2 and 5: a mailbox message moves one 21-byte fragment per two
  mailbox exchanges (stop-and-wait, replies prepared first). A full HELLO
  (949 bytes, 46 fragments) takes about 92 mailbox exchanges: ~0.1 s at
  1 kHz, ~0.9 s on I2C at 100 Hz. The spike should check whether that is
  acceptable at bring-up, or whether the node should issue mailbox exchanges
  faster while disarmed.
- Phase 2: the encoder `sample_offset_us` is from the start of the exchange
  before the one carrying the reply; the spike measures how well each
  transport's exchange-start event serves it.
- Phase 1's PR is the first PR filtered by Phase 0's CI filter: check the
  `changes` job's selection (a `protocol/` change selects most host and
  package jobs too).
