# Phase M4a — Identity, errors and system commands

Next: M4a implementation is complete. [Draft PR #232](https://github.com/drivelinkorg/drivelink_v2/pull/232) is in review.

Approved 2026-12-11. Base: `main` at `f104ef3`, including the M3 review
fixes. Target the `multi_controller-v13` integration branch. Estimated
2,600–3,700 changed lines excluding generated output. D 7, I 9.

## Agreed decisions

- Core 13, diagnostics 4, agent 4. In GET_INFO, replace the six-byte ID with
  a u8 length and 1–16 bytes. Append MCU kind u8, cores u8, board ID u16 LE,
  board hash u32 LE and transport u8 after link_trial_ms. The agent's device
  list permits zero length for an unknown ID and keeps the last ID offline.
  GET_INFO and Online require a nonempty ID.
- Describe and its hash use the running registry, including the system and
  loop types. Hash in stable type-ID order, including the registered types'
  generated pin requirements and the live vdev descriptor override.
- Diagnostic records use the ten portable categories in design order (0–9)
  followed by the raw i32 code. OTA adopts the same categories in M4c.
- System op 12 enters the loader only when disarmed and after the reply
  drains. Cancel on transmit or drain failure. Detail 62 reports unavailable
  loop cores, and detail 63 reports unavailable UART settings. A USB board
  keeps the UART settings in Describe but refuses edits before staging and
  leaves the factory UART pins available to modules.

## Checklist

- [x] Update definitions, codecs, generator and Python HIL codec. Verify
  wire bytes, malformed IDs, version refusals and hash inputs.
- [x] Implement firmware and vdev support. Test registered types and paging,
  single-core factory and refusal paths, USB pin policy, and loader dispatch.
- [x] Update the CLI, GUI, agent, ROS consumers and protocol docs. Run vdev
  integration with the S3 and WeAct profiles, including agent history.
- [x] Run the S3 bare suite, UART HIL and loader smoke. Verify ROM
  synchronization with automatic reset disabled and the same ID and
  restored configuration after returning to the app.
- [x] Finish the M4a software gates.
- [x] Record validation and the phase handoff and open the draft PR.

The `gen`, `hil-unit`, `native`, `aux-native`, `host-win`, `host-linux`,
`agent`, and `ros` checks passed. The Windows host check passed separately
before the remaining quick checks. The `fw-s3`, `fw-nolog`, and
`fw-s3-hil-app` builds passed.

The [hardware log](../hardware-log.md) records 22 passing bare-board
cases, 22 passing standalone UART cases, and the loader probe on COM3.
Both campaigns verified the restored normal image and saved settings.
The explicit-image OTA test stays in M4c.
