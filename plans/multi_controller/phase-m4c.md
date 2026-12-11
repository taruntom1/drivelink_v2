# M4c — App descriptor, OTA identity and structured diagnostics

Next: M4c is complete. [Draft PR #236](https://github.com/drivelinkorg/drivelink_v2/pull/236) is open for review into `multi_controller-v13`.

- [x] Define the little-endian app descriptor, stamp the ELF hash into S3 images, and verify the normal flash and package paths. Test malformed and duplicate descriptors.
- [x] Use the descriptor for SDK preflight and firmware staging validation. Accept capability table updates for the same MCU and board, and verify the uploaded descriptor's identity before confirming. Add the portable OTA error category and preserve offset reconciliation, rollback and explicit confirmation.
- [x] Add `GetTaskStats` and `GetCrashRecord`. Keep the small capture in retained S3 RAM and check both the guarded panic and watchdog paths. Reserve the USB link-loss diagnostic for M7.
- [x] Expose the reads through the SDK, CLI and GUI. Move the A3 stack and placement checks onto the link and decode saved crash addresses with the matching ELF. Update the vdev, Python HIL, generated definitions and protocol docs.
- [x] Run the scoped Windows and S3 builds, including packaging, and `quick`. Run the bare and guarded S3 suites, UART HIL, ROM loader, OTA confirmation, rollback, interruption and rejection, and both diagnostics reads. Restore the original firmware and configuration. Record any deferred bench criteria.
- [x] Record validation and handoff, then open the draft PR into `multi_controller-v13`.

Estimate: 2,900–3,800 changed lines excluding generated files. Difficulty 8, importance 9.

## Validation

- At `0220965`, `host-win`, `native`, `aux-native`, `hil-unit`, `fw-nolog`, `fw-s3-hil-app`, and `fw-s3-package` passed across local runs. At `0cd4042`, `gen` passed after omitting unrelated Codex Sites Git credentials from the offline test process. Windows environment mocking had dropped an empty Git config value in the previous runs.
- S3 run `20261211-113230-dcd2a8c` passed 50 cases, including explicit OTA, panic and watchdog reads, link stack marks, and UART HIL. ROM loader entry also passed. The original confirmed firmware, disarmed state and saved settings were restored and verified.
- Focused run `20261211-151655-0cd4042` confirmed that panic and watchdog records preserve the PC, task and ELF hash and report zero for unavailable exception registers. `jtag.py decode` resolved the captured watchdog PC using the matching ELF. The original firmware and settings were restored again.
