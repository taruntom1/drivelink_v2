# FlySky receiver Phase 3 · Virtual device and CLI smoke test

**Status** · Approved by the user on 2026-11-29

Phase 3 starts from `4bf0268`, which includes the merged
[Phase 2 PR #140](https://github.com/taruntom1/drivelink_v2/pull/140).
It verifies the [receiver requirements](requirements.md) through the generic
host path and provides the virtual fixture and smoke results needed for
[Phase 4](implementation-plan.md#phase-4--dedicated-receiver-panel).

## Virtual receiver

- Add an opt-in `--flysky-receiver` vdev option. Register the existing
  `receiver.flysky` type at boot when the option is enabled. The test adds
  an instance on the factory `sensor` loop through the CLI and supplies an
  allowed virtual RX pin through the ordinary pending layout and Save flow.
- Build the portable receiver and module sources into `drivelink_native_core`.
  Supply the native `ByteSource` factory in `host/vdev/`. The actual module
  handles decoding, channel binding, freshness, and calibration. The source
  uses fixed-size frames and a bounded, allocation-free read on the sensor loop.
- Start with no bytes on each boot. Use the existing sequenced scenario file
  to select valid frames, corrupt frames, or silence. The valid stream cycles
  through distinct, ordered ten-channel patterns with values on both sides of
  center and beyond the default endpoints. Corrupt frames carry a different
  payload and a bad checksum. Returning to valid frames exercises recovery.
  Share the source mode between the scenario handler and loop with an atomic
  value. Document the option and scenario commands in `host/vdev/README.md`.

## CLI smoke test

- Add `host/test/flysky_smoke.py` with a virtual mode that launches vdev on an
  ephemeral TCP port with temporary state and a scenario file. Follow the
  existing host smoke conventions for CLI JSON, bounded waits, and cleanup.
  Reuse the generic CLI operations for device discovery, provisioning,
  subscriptions, actions, Save, and reboot.
- Discover the type, its items, and the sensor loop by name. Subscribe to all
  20 channel values and all three sample status signals in one group. In
  virtual mode, require waiting flags and the unavailable age sentinel before
  input, both complete raw patterns while fresh, and the expected normalized
  value for each raw value. Confirm that corrupt frames preserve the previous
  sample and its timestamp, silence keeps the sample stale, and valid frames
  refresh it. Assert transitions against reported sample ages and use bounded
  polling to allow for desktop scheduling.
- Apply an asymmetric calibration to one channel and compare the resulting
  stream against the expected scaling. Verify that a rejected edit leaves the
  applied calibration intact. Change `timeout_ms`, Save, reboot, rediscover
  the instance, and read back the three calibration fields and the timeout.
  Check waiting after reboot, then verify that the next valid frames use the
  saved calibration and expire at the saved timeout.
- Add an explicit physical mode for Phase 5. Use a direct serial endpoint,
  an operator-supplied UART and RX GPIO, and the bench preflight for a disarmed
  device with a clean loops-only layout and idle groups. Require the bench
  conditions in the [hardware checklist](../hardware-checklist.md#flysky-fs-ia10b-receiver).
  Prompt the operator to move all ten channels and interrupt and restore i-BUS
  input. Use observed samples to check scaling, stale retention, and recovery.
  Clear the test group, remove the temporary instance, and verify the original
  saved configuration after restoration, including when a check fails.
  Document how to run both modes in `host/README.md`.

## Decisions for approval

- Use one opt-in fixture with manual scenario steps so the CLI smoke test and
  the Phase 4 panel can hold each receiver state while observing it.
- Use ephemeral TCP for the automated receiver check. The physical mode uses
  the same CLI discovery and assertion logic with operator-driven input. Run
  the virtual mode from the existing host integration suite on Windows and
  Linux with isolated vdev state.

## Validation and completion

- Run the focused virtual smoke against the built vdev and CLI. Check that
  ordinary vdev launches still expose their existing registry and that the new
  host integration coverage passes on Windows and Linux. Run
  `python tools/validate.py --only gen native host-win host-linux` on Windows
  with WSL, with zero-warning builds. Report any unavailable checks left to CI.
- Record the passing virtual smoke command and result in the Phase 3 PR against
  `codex/flysky-receiver`. Physical execution, UART loss and timing under real
  receiver traffic, and transmitter-loss observations are tracked in Phase 5.
