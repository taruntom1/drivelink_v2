# M1 — ESP32-S3 project move

Next: Move the ESP32-S3 IDF project and update its build entry points.

M0 and the CI-gate PR are merged. M1 is a behavior-neutral move under D-5,
D-51 and D-76. Estimated size is 400–700 edited lines, excluding unchanged
moves. Difficulty 5, importance 8.

## Agreed decisions

- Verify the private nightly's existing integration in the DriveLink PR
  (D-78). The private workflow delegates to `tools/hil.py` in the tested
  checkout. Keep its nightly command, receipt and report formats.
- Keep the standalone UART HIL app and shared components in their current
  directories. Keep `fw-nolog` until M5, CI job IDs and package artifact names
  stable, and JTAG lookup working across both worktree layouts.

## Checklist

- [ ] Move the project, make its CMake dependencies explicit and update
  validation, packaging, developer, version and debugger entry points. Run
  the normal, no-log, UART HIL app and package checks on Windows.
- [ ] Update affected-path selection, VS Code and the current instructions.
  Verify the relocated target, shared components, UART HIL app and private
  nightly entry point with `gen`, `hil-unit` and the selection tests.
- [ ] Compare clean normal images at the same app version and ESP-IDF release.
  Verify the effective config, partition table and application sections and
  account for metadata differences. Run the bare S3 suite and verify layout
  restoration and disarm. Log evidence or record a bench blocker and criteria.
- [ ] Run `quick`, record the handoff and open the draft PR into `main` with
  `ci:full`. Every selected CI job must pass before merge.
