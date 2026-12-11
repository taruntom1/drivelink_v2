# M4c — App descriptor, OTA identity and structured diagnostics

Next: Finish local validation, then run the guarded S3 bench checks.

- [x] Define the little-endian app descriptor, stamp the ELF hash into S3 images, and verify the normal flash and package paths. Test malformed and duplicate descriptors.
- [x] Use the descriptor for SDK preflight and firmware staging validation. Accept capability table updates for the same MCU and board, and verify the uploaded descriptor's identity before confirming. Add the portable OTA error category and preserve offset reconciliation, rollback and explicit confirmation.
- [ ] Add `GetTaskStats` and `GetCrashRecord`. Keep the small capture in retained S3 RAM and check both the guarded panic and watchdog paths. Reserve the USB link-loss diagnostic for M7.
- [x] Expose the reads through the SDK, CLI and GUI. Move the A3 stack and placement checks onto the link and decode saved crash addresses with the matching ELF. Update the vdev, Python HIL, generated definitions and protocol docs.
- [ ] Run the scoped Windows and S3 builds, including packaging, and `quick`. Run the bare and guarded S3 suites, UART HIL, ROM loader, OTA confirmation, rollback, interruption and rejection, and both diagnostics reads. Restore the original firmware and configuration. Record any deferred bench criteria.
- [ ] Record validation and handoff, then open the draft PR into `multi_controller-v13`.

Estimate: 2,900–3,800 changed lines excluding generated files. Difficulty 8, importance 9.
