# Phase A3 — Runner, evidence, and bare-board safety

Branch `hil_automation-phase-a3` targets `hil_automation`. A2 is merged.

**Next:** Validate the runner and publish the draft PR.

- [x] Record the plan and pin rule. Runner-managed GPIOs must be declared unconnected. Verify the lock, inventory and board before driving them. Direct runs retain per-run approval. Wired coverage starts with the qualified Phase C harness.
- [x] Share one lock across worktrees and WSL lending through detach. Verify pytest delegation. Warn before physical GUI checks open the port. Split motor and servo functional and pool cases and resolve every automated pin from the inventory.
- [x] Collect marker metadata, select suites, preflight and snapshot. Build and verify normal, bench and UART HIL images, write only the verified active app slot, run pytest and isolate one retry. Restore the normal image and layout, test bench refusal, and retain a recovery record on uncertainty.
- [x] Report each attempt, preserve logs, validate evidence offline, draft the hardware-log row, and enforce per-image stack floors and regressions. Link only covered hardware checklist criteria.
- [ ] Run offline checks, including the full validation gate for CI changes. Run two first-attempt bare-bench passes with COM4, a deliberately stricter stack reference, and the 22 UART HIL cases separately. Verify restoration, compare the drafted row, log actual runs, and defer checks whose hardware or approval is unavailable. Update the A3 handoff and open a draft PR.

A4 owns affected selection. Phase B owns scheduling. Two-board aux and WSL agent/ROS runs stay manual. In A3 the local nightly selector includes the UART HIL app.
