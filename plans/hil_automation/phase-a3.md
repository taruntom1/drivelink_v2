# Phase A3 — Runner, evidence, and bare-board safety

Branch `hil_automation-phase-a3` targets `hil_automation`. A2 is merged.

**Next:** Complete the physical gate when COM4 and a verified unloaded inventory are available.

- [x] Record the plan and pin rule. Runner-managed GPIOs must be declared unconnected. Verify the lock, inventory and board before driving them. Direct runs retain per-run approval. Wired coverage starts with the qualified Phase C harness.
- [x] Share one lock across worktrees and WSL lending through detach. Verify pytest delegation. Warn before physical GUI checks open the port. Split motor and servo functional and pool cases and resolve every automated pin from the inventory.
- [x] Collect marker metadata, select suites, preflight and snapshot. Build and verify normal, bench and UART HIL images, write only the verified active app slot, run pytest and isolate one retry. Restore the normal image and layout, test bench refusal, and retain a recovery record on uncertainty.
- [x] Report each attempt, preserve logs, validate evidence offline, draft the hardware-log row, and enforce per-image stack floors and regressions. Link only covered hardware checklist criteria.
- [x] Run the local A3 software checks and the offline negative stack tests. Verify the drafted log row and open [draft PR #204](https://github.com/taruntom1/drivelink_v2/pull/204) with the full CI matrix.
- [x] Apply the 2026-12-08 review fixes. The guarded flash runs the exported ESP-IDF Python, and delegation checks the private token and a live owner instead of the parent PID (a Windows venv `python.exe` is a launcher). The recovery record notes whether a write or test began; with neither, a board still matching preflight clears it. Run folders sit beside the shared lock. Restore sends DISARM and flashes through a latched fault. `preflight` and `bench_fw.py` flashes honour the lock and a pending recovery, and `wsl_serial.py run` passes its token to the lent command. GUI bench tests fail on contention, an interrupted restore keeps its recovery command, reruns are counted in the summary and log row, and the inventory refuses firmware-reserved GPIOs.
- [x] Merge [PR #204](https://github.com/taruntom1/drivelink_v2/pull/204) into `hil_automation` (2026-12-08) after fixing the aux recovery tests' lock isolation and two GUI test races CI exposed.
- [ ] Complete the physical gate after per-run pin approval. Run two first-attempt bare-bench passes with COM4, seed the per-image stack references, trip a temporary stricter reference, and run all 22 UART HIL cases separately. Verify restoration and record the runs in the hardware log.

The local gen, native, aux-native, host-win and hil-unit checks passed. The
14 applicable vdev cases passed, and the normal, bench and UART HIL images
built and passed identity checks. Local full validation started, with the
guide check deferred to CI because npm is unavailable. The physical gate is
deferred because only COM3 enumerated and the worktree has no verified bench
inventory.

A4 owns affected selection. Phase B owns scheduling. Two-board aux and WSL agent/ROS runs stay manual. In A3 the local nightly selector includes the UART HIL app.
