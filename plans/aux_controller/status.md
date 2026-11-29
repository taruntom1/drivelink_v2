# Auxiliary controller — Status

[Design](design.md) · [Implementation plan](implementation.md). Feature branch
`aux_controller`; each phase is a PR from `aux_controller-phase-<N>`.

States: planned, in progress, in review, merged. A phase split into
sub-phases gets one row per sub-phase (`3a`, `3b`, …) in place of its own.

| Phase | Scope | State | PR |
|---|---|---|---|
| 1 | Link protocol library | planned | |
| 2 | SPI link spike | planned | |
| 3 | Core hook and shared module logic | planned | |
| 4 | Aux firmware common | planned | |
| 5 | DriveLink node and aux module types | planned | |
| 6 | ESP32-S3 aux target | planned | |
| 7 | Two-devkit HIL | planned | |
| 8 | STM32F411 target | planned | |
| 9 | Aux firmware updates (core v13) | planned | |
| Promote | `aux_controller` → `main` | planned | |

## Notes for later phases

- Nothing in the repo may be named `aux` (with or without an extension):
  Windows reserves the name and Git for Windows refuses the path.
