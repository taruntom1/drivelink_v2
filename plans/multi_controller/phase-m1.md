# M1 — ESP32-S3 project move

Next: Done. M1 is in review.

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

- [x] Move the project, make its CMake dependencies explicit and update
  validation, packaging, developer, version and debugger entry points. Run
  the normal, no-log, UART HIL app and package checks on Windows.
- [x] Update affected-path selection, VS Code and the current instructions.
  Verify the relocated target, shared components, UART HIL app and private
  nightly entry point with `gen`, `hil-unit` and the selection tests.
- [x] Compare clean normal images at the same app version and ESP-IDF release.
  Verify the effective config, partition table and application sections and
  account for metadata differences. Run the bare S3 suite and verify layout
  restoration and disarm. Log evidence or record a bench blocker and criteria.
- [x] Run `quick`, record the handoff and open the draft PR into `main` with
  `ci:full`. Every selected CI job must pass before merge.

## Evidence

- Windows ESP-IDF 5.5.2 passed `fw-s3`, `fw-nolog`, `fw-s3-hil-app` and
  `fw-s3-package` at zero warnings. The no-log build passed
  `LOG_LOCAL_LEVEL=ESP_LOG_NONE` to all 68 first-party compile commands and
  to none of the SDK or protocol commands.
- Clean normal builds at app version `0.3.2` had byte-identical effective
  `sdkconfig.h`, partition-table binary and initial OTA data. Comparing the
  647 application object files found the same executable code. Allocated
  data and relocation differences came from two ESP-IDF build descriptors
  and three HAL assertion source paths. The longer strings shifted linked
  read-only data and its address references.
- Windows `gen` and `hil-unit` passed. The affected-path tests cover the
  moved startup, partition and config files, shared components, UART HIL
  app and notices. The HIL test exercises the private nightly command and
  its busy receipt without opening the bench ports.
- Windows `quick` passed all five checks at `d496b15`, using passing
  results for the same inputs. The package check also passed after fixing
  shared license paths in the relocated manifest at `68af00e`.
- The bare S3 run `20261210-112735-d496b15` passed 22 cases with no reruns
  and verified the normal image, saved layout, disarm and refusal of the
  bench crash command. The explicit-image OTA case remains in M4c's S3
  gate. See the [hardware log](../hardware-log.md).
