# M4c — App descriptor, OTA identity and structured diagnostics

Next: Correct the raw watchdog fault fields, rerun the focused bench cases and finish `gen` before opening the draft PR.

- [x] Define the little-endian app descriptor, stamp the ELF hash into S3 images, and verify the normal flash and package paths. Test malformed and duplicate descriptors.
- [x] Use the descriptor for SDK preflight and firmware staging validation. Accept capability table updates for the same MCU and board, and verify the uploaded descriptor's identity before confirming. Add the portable OTA error category and preserve offset reconciliation, rollback and explicit confirmation.
- [ ] Add `GetTaskStats` and `GetCrashRecord`. Keep the small capture in retained S3 RAM and check both the guarded panic and watchdog paths. Reserve the USB link-loss diagnostic for M7.
- [x] Expose the reads through the SDK, CLI and GUI. Move the A3 stack and placement checks onto the link and decode saved crash addresses with the matching ELF. Update the vdev, Python HIL, generated definitions and protocol docs.
- [ ] Run the scoped Windows and S3 builds, including packaging, and `quick`. Run the bare and guarded S3 suites, UART HIL, ROM loader, OTA confirmation, rollback, interruption and rejection, and both diagnostics reads. Restore the original firmware and configuration. Record any deferred bench criteria.
- [ ] Record validation and handoff, then open the draft PR into `multi_controller-v13`.

Estimate: 2,900–3,800 changed lines excluding generated files. Difficulty 8, importance 9.

## Validation checkpoint

- At `0220965`, `host-win`, `native`, `aux-native`, `hil-unit`, `fw-nolog`, `fw-s3-hil-app`, and `fw-s3-package` passed across local runs. `gen` passed the protocol and capability generators and failed in temporary Git repository tests. The Windows process lost the empty `GIT_CONFIG_VALUE_0` during environment mocking. Rerun offline `gen` with the unrelated Sites Git configuration omitted from the subprocess.
- S3 run `20261211-113230-dcd2a8c` passed 50 cases, including explicit OTA, panic and watchdog reads, link stack marks, and UART HIL. ROM loader entry also passed. The original confirmed firmware, disarmed state and saved settings were restored and verified.
- The watchdog record returned a valid PC, task and ELF hash, but its raw cause and address looked like context data. Read those registers only for a real CPU exception, then repeat the affected guarded checks on the new firmware.
