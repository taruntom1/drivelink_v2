# M4 promotion

Next: The phase work is complete. [Promotion PR #239](https://github.com/drivelinkorg/drivelink_v2/pull/239)
requires green ci:full and maintainer review before merge.

- [x] Prepare a merge of main into multi_controller-v13 with both branch
  histories. Keep the M4 and M6 handoffs and hardware log entries. Keep
  D-85 for M6 and use D-102 for the M4a portable errors decision.
- [x] Compare S3 application and aux firmware inputs, generated data,
  and the bench and build paths with the pre-sync v13 branch.
  Reuse the recorded M4 passes if the inputs and test paths are equivalent
  (D-103). Repeat affected cases if equivalence cannot be shown.
- [x] Run quick, fw-s3, fw-s3-hil-app, fw-nolog, fw-s3-package, aux-s3
  and fw-h723 locally. Record the results and outstanding bench cases.
- [x] Open the sync PR into multi_controller-v13. A maintainer merges it
  with a merge commit to preserve main ancestry.
- [x] Verify that the current main is an ancestor of multi_controller-v13.
  Open the promotion PR into main with ci:full. Every selected CI job
  must pass before merging.

Estimated new edits: 100–200 lines of plan and conflict resolution.

## Sync validation

- Compared merge commit 37efb0e with the v13 tip 5fb512a. The S3 application
  and aux firmware, protocol and board data, host and UART HIL sources,
  generators and package inputs are identical. The bench helper adds a
  separate H723 mode. All six S3 dry runs produce identical commands and
  configuration guards. The STM32 sources and vendor files match main
  at 39f31a8.
- All six scoped checks and all five checks in quick passed on Windows
  at 37efb0e. The 23 bench helper tests passed. The sync PR touches CI
  inputs, so the affected selector schedules all PR jobs on amd64.
  The promotion PR still needs ci:full.
- The recorded M4a–M4c S3 passes apply to the equivalent paths. See the
  [hardware log](../hardware-log.md) for ROM loader, bare-board, UART HIL,
  explicit OTA and guarded crash evidence. The
  [M4b2 two-devkit smoke](../hardware-checklist.md#m4b2-aux-link-v3-on-the-devkit-pair)
  remains deferred to M8. COM5 was absent on 2026-12-12.

## Promotion handoff

- Sync PR #238 merged as 42ed694. Verified that main at 39f31a8
  is an ancestor and the merge carries the checked sync tree.
- Windows quick passed after serializing Windows host tests. The sync CI
  run passed all selected jobs. The promotion runs the full CI matrix.
