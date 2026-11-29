# FlySky receiver Phase 4 · Dedicated receiver panel

**Status** · Approved by the user on 2026-11-29

Phase 4 starts from `9a43303` on `codex/flysky-receiver`, which includes
merged phases [1](https://github.com/taruntom1/drivelink_v2/pull/139),
[2](https://github.com/taruntom1/drivelink_v2/pull/140), and
[3](https://github.com/taruntom1/drivelink_v2/pull/142). The Phase 3 PR
records a passing `host-flysky-smoke` on Windows and Linux.

## Receiver tab

- Add a **Receiver** tab to Layout for the discovered `receiver.flysky` type.
  Put the panel and its typed C++ logic in `host/gui/modules/receiver.flysky/`,
  register the logic through `registerModulePanels()`, and use the existing
  Qt controls and theme. Display channels 1–10 together in receiver order, with
  a raw number and a signed normalized value for each channel.
- Read all 23 signals from the existing Layout live group. Use
  `sample.present`, `sample.fresh`, and `sample.age_us` to show **Waiting**,
  **Fresh**, or **Stale**, with age once a valid sample exists. Keep the last
  values visible during receiver staleness. Use Layout's telemetry status
  when transport stops, the node is unavailable, or the group cannot carry
  all 23 signals. Display an unavailable state and a reason instead of
  presenting a partial or old-connection sample as current. Use the
  device-reported age and freshness for the i-BUS stream.
- Reuse Layout's selected-node subscription and ownership lifecycle. Clear
  panel-local drafts and feedback on selection change, disconnect, or reboot.
  On reconnect or reload, use the new session's parameter snapshot and
  telemetry. Keep error feedback inline and DISARM accessible.

## Calibration

- Show the device-applied minimum, center, and maximum for all ten channels.
  Reconstruct endpoints from `chN.center`, `chN.below_center`, and
  `chN.above_center`. The Params table applies the operator's search and
  filters, so expose the selected node's configured parameter values through
  a generic, unfiltered view of the existing GUI snapshot. Keep receiver
  names, endpoint arithmetic, and validation in the panel.
- Give one selected channel at a time an inline editor prefilled from the
  device. Validate integers, `minimum < center < maximum`, center
  `0–4095`, and endpoint distances of `1–4095` counts. Show invalid input or
  device rejection beside the edit, with the previously applied values
  visible. Use the discovered `calibration_set` action key and submit once
  through Layout's action checks. Show an interrupted or unanswered action
  as uncertain and reconcile through the existing configuration refresh.
- Apply updates the device's working calibration. Show the refreshed device
  readback and use the existing global **Save** to persist it. Document the
  workflow and the difference between receiver staleness and missing GUI
  telemetry in the panel README and the GUI README.

## Decisions for approval

- Use one selected-channel editor alongside the ten visible rows and the
  existing global Save control.
- Require a complete 23-signal Layout group for live receiver readings.
  If device limits prevent that group, explain the limit in the panel so
  each displayed sample always comes from one group frame.

## Validation and completion

- Extend `gui-panels` with QtTest coverage of status and age mapping,
  endpoint reconstruction and validation, and the inline edit workflow.
  Exercise missing and partial telemetry, invalid ordering, and the
  supported integer boundaries.
- Use an isolated vdev with `--flysky-receiver` and the existing scenario
  commands in the offscreen GUI tests. Verify ten-channel ordering and
  values against the generic live rows, waiting before input, fresh data,
  corrupt frames, stale values and age, then recovery. Verify a valid edit
  updates the device snapshot and affects normalized readings, an invalid
  edit preserves the previous calibration, and Save plus reboot reloads
  the edited values. Verify that leaving Layout or disconnecting clears the
  GUI-owned group and that reboot or reconnect discards old panel state.
- Run the focused `gui-panels` and `host-flysky-smoke` CTest checks during
  iteration, then `python tools/validate.py --only gen native host-win host-linux`
  with zero-warning builds. Record the results and checks left to CI in
  the PR against `codex/flysky-receiver`.
- Phase 4 completes when the dedicated panel passes the virtual-device GUI
  checks and the PR is ready for review. Physical receiver acceptance is
  tracked in [Phase 5](implementation-plan.md#phase-5--physical-receiver-verification-and-close-out).
