# Phase B1 — Dispatched and nightly HIL

Branch `codex/hil-automation-phase-b1` targets `hil_automation` in [draft PR #209](https://github.com/drivelinkorg/drivelink_v2/pull/209). A3 is merged.

**Next:** Dispatch the qualification commit and verify the private artifact and public PR comment.

- [x] Confirm `aux_controller` is already contained in `hil_automation`. Create the private [control repository](https://github.com/drivelinkorg/drivelink-hil-ops), and require an approving review on `hil_automation`, including for administrators.
- [x] Add the opt-in host build and JSON outcome to `tools/hil.py`. Test a busy owner, stale takeover, corrupt lock, pending recovery and a failed host build before port discovery. Guard the public workflows against the bench label.
- [x] Implement dispatch and the gated 04:17 IST schedule in the private `.github/workflows/hil.yml`. Test branch and SHA resolution, trigger isolation, exact evidence selection, and the public comment renderer.
- [x] Provision the non-admin Windows runner service in the private repo, configure the verified service inventory and shared lock path, and install the organization-owned comment App.
- [x] Complete the [A3 physical gate](../hardware-checklist.md#phase-a3-automated-criteria). Run `bare-bench` twice without reruns under the approved unloaded inventory, seed the COM4 stack baselines, trip a stricter temporary baseline, and pass the 22 UART HIL cases. Review and log the restore evidence.
- [x] Dispatch while a manual process holds the shared lock and verify the installed runner skips before host validation or serial access.
- [ ] Dispatch the reviewed B1 branch and full SHA. Verify its private artifact and the comment on the matching PR.
- [ ] Set `HIL_NIGHTLY_ENABLED=true` in the private repo after qualification and dispatch pass and `hil_automation` contains the runner flags. Log three consecutive qualifying scheduled nights and add the B1 handoff to [status.md](status.md).

## Gate

- Run `gen`, `hil-unit` and `host-win` in DriveLink and the offline workflow tests in the control repository.
- `hil.py review RUN` must validate the evidence and match the verdict. Confirm normal firmware, saved layout, disarm and bench-command refusal. The two pool checks may defer if eligible pins are short. Local and scheduled `nightly` may defer the OTA case that needs explicit image binaries.
- Each scheduled night must execute the intended cases, including all 22 UART HIL cases, with COM4 stack evidence, verified restore and a private artifact. A reported firmware failure can count if the runner fulfilled those criteria. A busy, missed, incomplete or harness-error night restarts the streak.
- Add the actual run IDs and workflow run IDs to the hardware log. `hil.py log RUN` drafts each row. Record any remaining hardware deferrals with their pass criteria.

## Commissioning evidence to date

- The private [dispatch rejection check](https://github.com/drivelinkorg/drivelink-hil-ops/actions/runs/48084576595) rejected a SHA that differed from the branch tip. GitHub skipped both the bench and the publisher.
- An offline Windows control-job check fetched the published SHA and reported `Skipped: bench busy` for a real live lock in a temporary directory. It created no host build or report and required no inventory or serial port.
- The installed runner returned `Skipped: bench busy` in the private [Windows contention check](https://github.com/drivelinkorg/drivelink-hil-ops/actions/runs/48126655709). It skipped before host validation and serial access.
- On 8–9 December 2026 IST, the two bare-bench passes each ran 27 cases on the first attempt, with only the explicit-image OTA case deferred. The minimum free stack across both images was 1,604 B. The expected strict-reference failure and all 22 UART passes are in the [hardware log](../hardware-log.md). All four runs verified normal restoration and disarm.
