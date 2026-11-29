# Host overhaul close-out

Historical handoff for the firmware and host overhauls. The active [hardware checklist](../hardware-checklist.md) has the pending checks and bench state. See the [host briefs](host-steps.md), [finished host steps](host-overhaul-done.md) and [firmware status](firmware-status.md) for implementation history.

H6 closed in [PR #108](https://github.com/taruntom1/drivelink_v2/pull/108), and the host overhaul was promoted to main in [PR #109](https://github.com/taruntom1/drivelink_v2/pull/109).

## Handoff for HW

- Run the deferred rows as their hardware becomes available. The
  [Pi guide](https://taruntom1.github.io/drivelink_v2/pi/prepare/) and
  [ROS 2 guide](https://taruntom1.github.io/drivelink_v2/ros/install/) cover
  packaged setup. Correct any walkthrough that differs from the observed behavior.
- **Traps:**
  - **WSL runs in mirrored networking** (the user's `.wslconfig`, 2026-11-20): WSL holds the PC's LAN address on eth1, localhost forwarding still works (the `benchRemote` setup), but the GUI on the same PC cannot find or reach a WSL agent's LAN address. See [docs/bench.md](../../docs/bench.md), "Finding the agent (mDNS)".
  - **vdev serves one TCP client** and closes its TCP link on REBOOT: through the agent a TCP vdev reboot is device loss. A vdev on a PTY (`--pty`) keeps its port.
  - **Git Bash mangles `wsl --cd /mnt/...`**: run WSL commands from PowerShell (or set `MSYS_NO_PATHCONV=1`); PowerShell expands `$(...)` inside a `bash -c` string, so put WSL scripts in files.
  - **The descriptor hash** covers `registry.yaml`, so any registry edit changes `host/test/fixtures/cli-golden.json` (`descriptor_hash`).
  - **GCC 13.1 -O3 sees paths -O0 doesn't** (H2g): a new release-only warning fails `installer`, not `host-win`.
  - **Parallel builds** in one build directory corrupt the static libraries; give subagents their own build directories. A test binary built while a header was mid-edit can crash from a layout mismatch: rebuild.
  - **dpkg runs maintainer scripts with a fixed PATH without `/usr/local`** (seen in H3c): a `systemctl` stand-in for container tests must be in `/usr/sbin`. `runuser` stays between a test and the agent and dies by the signal; `setpriv` execs it.
  - **`gui-backend` `firmwareUpdateAbortAndLostReboot` is timing sensitive** (seen in H3c, no GUI change): it failed twice inside the gate's `host-linux` ctest in WSL and passed alone, as a whole suite and on the next gate run. Rerun the gate before suspecting a change.
  - **Docker Desktop** is installed on the PC (`%LOCALAPPDATA%\Programs\DockerDesktop`) and stopped by default. H3c and H3d started it to run the CI container tests locally and stopped it afterwards.
  - **apt in the H3d checks:** apt-get update exits 100 on every refusal (another key, unsigned, a changed index) and does not download a size-0 `Packages`. The local `ros-deb-install` check covers both Ubuntu suites on this PC; CI exercises both architectures.
  - **ROS in Docker:** mount the checkout read-only and give colcon `--log-base` for every verb (`test-result` too) or it writes `log/` into the checkout. Images `drivelink-ros:jazzy` and `drivelink-ros:lyrical` are cached locally (rebuilt when `setup_linux.sh` changes). Start Docker Desktop for `ros-jazzy`, stop it afterwards.
  - **ros2_control:** Jazzy's URDF parser needs links and joints beside the `<ros2_control>` block; `ros2_control_node` aborts when a component fails its initial activation; after every fault it logs a harmless "state interface not in available list (multiple cleanup calls)" warning.
  - **GCC 13 at -O2 (ros-jazzy):** a false `-Wstringop-overflow` on a small vector grown by push_back then insert (fixed in `Session::Impl::begin` by reserving); the other builds are -O0 or GCC 15 and never saw it.
  - **take_lease refuse** checks the holder, then Takes: a GUI Take between the two is preempted (documented; no wire change).
  - **The flaky native test** (`test_configurable_loops.cpp:246`), the **host-win `motor_smoke` velocity assertion**, and rare `host-integration` timing assertions in WSL under load still hold.
  - **A DISARM of a disarmed device rewrites `last_disarm_reason`** (H4b): the agent's lease-end DISARM turns a watchdog disarm's reason 2 into 1 a moment later. Read the reason at the armed → disarmed transition (`Harness::disarmReasons()`, the plugin's observer), not afterwards.
  - **A colcon build directory is bound to the worktree it was configured from** (H4b): building another worktree's sources needs its own directory.
- **Open edges:**
  - The agent's Session `events` deque (4096) is never drained; bounded, only memory (H3a-1 review finding, deliberately left). The CLI's agent event queue is the same.
  - LIST paging with a small `max_payload` is unit-tested only (vdev reports 1024).
  - A CLI client of a device that goes offline exits 4 (timeout), not 3 (connection).
  - An ARM in flight at a lease end and ARM's `Busy/None` after a handoff are unit-tested and handled in the GUI, but not reproduced on vdev, which answers too fast.
  - A GUI that loses and regains the lease within one command setup clears its leftover group at the next setup (exact match only); not reproduced.
  - mDNS: IPv4 only; no name-conflict probing (two agents with one instance name both answer); a unicast query to port 5353 on a host with several advertised interfaces may get another interface's address.

## Steps

Finished work is recorded in the [firmware](firmware-status.md)
and [host](host-overhaul-done.md) archives.

| Step | Content | Hardware check | Review effort | State | PR |
|---|---|---|---|---|---|
| H6 | Cleanup, docs and promotion into `main` | reused prior bare-board and installed-GUI results | self | merged | [#108](https://github.com/taruntom1/drivelink_v2/pull/108) |
| HW | Run every open deferred check and fix issues found | motors, IMU, Pi, robot | per fix | planned | |

## Board state at the time

The JTAG step (2026-11-26) left the bare board on normal firmware `0.2.0+g7f853ad` (ELF build id `13e58749eb3f3086`, core v12), its link at 921600 on 43/44 (`link_trial_ms: 0`), running from `ota_0`. Device id `1cdbd446ff38`, empty name, control and sensor loops at 1000/100 Hz, and three instances that were already saved on it: `pid` (type 32), `a` (type 112) and `e` (type 113), all in the control loop. Disarmed (`flags: 4`). COM4 (the console) is connected. The CH343 (busid 1-1) is bound for usbipd and the WSL user is in `dialout`, so `tools/wsl_serial.py run` can lend it to the agent. See [bench ports and traps](../../docs/bench.md).

## Decision log

Close-out decisions that affect the HW handoff. Earlier decisions are in the
[host overhaul archive](host-overhaul-done.md).

| Date | Step | Decision | Why | Plan updated |
|---|---|---|---|---|
| 2026-11-23 | H6 | The user approved Codex self-review, promotion with HW still open, and retaining v0.1.1. H6 uses the [prior hardware results](../hardware-log.md) for bare-board and installed-GUI coverage. | H6 changes documentation and the CI branch trigger. The HW scripts and pass criteria carry forward. | yes ([H6 brief](host-steps.md#h6-close-out)) |

## Hardware results

One row per run in [hardware-log.md](../hardware-log.md). Firmware-era results are in [archive/firmware-status.md](firmware-status.md#hardware-test-results).
