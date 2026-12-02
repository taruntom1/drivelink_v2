# Auxiliary controller — Status

[Design](design.md) · [Implementation plan](implementation.md). Feature branch
`aux_controller`; each phase is a PR from `aux_controller-phase-<N>`.

States: planned, in progress, in review, merged. A phase split into
sub-phases gets one row per sub-phase (`3a`, `3b`, …) in place of its own.

| Phase | Scope | State | PR |
|---|---|---|---|
| 0 | Path-filtered CI for aux PRs | in progress | |
| 1 | Link protocol library | planned | |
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

None yet.

## Notes for later phases

- Nothing in the repo may be named `aux` (with or without an extension):
  Windows reserves the name and Git for Windows refuses the path.
- 2026-12-02: the plan was redone for the transport-agnostic design (SPI and
  I2C built and tested together) and closed-loop aux motors. Every phase is
  still planned; nothing from the old SPI-only plan was implemented.
- Phases 5 and 8: the Tune page backend and ROS `mapping.cpp` find
  controllers by item name (checked 2026-12-02); only the GUI gallery sample
  and tests name `controller.cascade_pid`. Re-check when the types land.
- The promote PR removes Phase 0's CI filter (the `changes` job, the
  `--affected` mode and its notes).
- Phase 9 must route the F411's link on the ROM bootloader's pins for each bus
  (AN2606), or Phase 11 can't recover it.
