# DC1b — Declarative config apply and verification

Approved in the implementation chat. Base `origin/declarative_config` at `9f1dbfe`.

## Implementation

- Add `applyConfig` and `verifyConfig` to the public config API. Keep reconciliation options separate from apply options. Return accepted operation count, save and reboot state, verification findings, and the original device error and rollback outcome.
- Use fresh GET_INFO and a status frame received after the wait starts, without consuming the caller's event queue or depending on its dispatcher. Bind requests to the snapshot's boot generation on the I/O thread. Apply the arm, safe-mode, dirty and link-trial guards before writes. Agent lease preflight and reboot orchestration belong to DC3.
- With `--discard-pending`, validate file structure and explicitly supplied descriptor values first. After DISCARD_PENDING and REVERT, reload and plan against the restored state. If REVERT returns NoSavedConfig, stop before applying or saving the file and report that live edits may remain.
- Execute the planner's ordered operations. Resolve ADD addresses and bindings from replies. Batch adjacent same-phase and same-domain writes, grouped by actual loop for live module writes, with payload, count and duplicate-ref boundaries. Detect an unexpected routing or applied-value mismatch. Save once after a change unless `--no-save` is set.
- Roll back definite failures with DISCARD_PENDING and REVERT, restoring accepted live writes REVERT cannot recover and the prior name on a never-saved device. Preserve the original error and report cleanup failures, possibly dirty state, and the pending-view discrepancy after rollback on a saved-not-rebooted device. On uncertain mutation or a boot change, stop mutations and direct the caller to reconcile with config diff.
- Refresh identity, layout, values and diagnostics and re-plan after apply. Report residual changes and, for live-only applies or verification after reboot, non-running configured entries. Report newly active diagnostics. Roll back a failed no-save verification on the same boot. Return post-SAVE verification failures with the save result.

## Checks and handoff

- Test through the public library against real-core vdev on TCP on Windows and Linux, with a Linux PTY smoke case. Cover factory apply and idempotence, new-loop placement and bindings, pin swaps, capacity changes, patch and reset, guards and discard, early staging and SAVE refusals, both rollback baselines, and verification. Use a scripted peer for uncertain replies and batch boundaries.
- Use vdev's `--test-fast-status` option for the apply integration suite. Sending status at twice the advertised rate gives the host's one-period wait room for CI scheduling delays. The frames still report real core state, including after discard and revert.
- Run `python tools/validate.py --only gen native host-win host-linux agent ros` and `git diff --check`, requiring zero warnings. Document the library API and exercise the installed consumer without JSON discovery. The bare-board check belongs to DC3.
- Mark DC1a merged in status, record the DC1b PR and checks, and leave the DC2 handoff. Open the PR against `declarative_config`.
