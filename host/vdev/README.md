# drivelink-vdev

A virtual device that runs the firmware [core](../../firmware/components/core/README.md) on the native [core_os](../../firmware/components/core_os/README.md) backend with [mod_mock](../../firmware/components/mod_mock/README.md). It has no hardware drivers. Host integration, GUI, agent and ROS checks use it in place of a board.

## Run

```sh
drivelink-vdev [--state DIR] [--port PORT | --pty] [--allow-crash] [--device-id HEX12] [--fail-writes-after N] [--scenario-file PATH] [--safe-mode] [--test-setting] [--link-trial-ms N]
```

| Option | Effect |
|---|---|
| `--state DIR` | State directory (default `vdev-state`); see [Persistence and crashes](#persistence-and-crashes) |
| `--port PORT` | Loopback TCP port (default 8765; 0 picks an ephemeral port). Prints `READY tcp://127.0.0.1:PORT` |
| `--pty` | Linux only: serve a raw PTY instead of TCP. Prints `READY serial:///dev/pts/N` |
| `--device-id HEX12` | Device id (default `02444c000001`), stable across reboot and reset; use distinct ids to simulate several boards |
| `--allow-crash` | Enables the core's bench-only crash and BenchStall operations (default off) |
| `--fail-writes-after N` | Fails persistent KV writes after N successful operations, for save and recovery tests |
| `--scenario-file PATH`, `--safe-mode` | GUI test controls; see [Scenario controls](#scenario-controls) |
| `--test-setting` | Adds one test-only `reboot_required` system param, `test.setting` (0:0:32512, u16, 1..100, default 10), for the pending-settings tests |
| `--link-trial-ms N` | Length of every [link trial](../../docs/protocol/core.md#link-settings-and-trial) instead of 30 s and 120 s |

None of these options affect hardware firmware.

## What runs

- The real core services, generated mock definitions and loop threads, including the factory layout, safe mode, arming, heartbeat and command monitor, mock emergency force, capture, the per-loop test generator and core events. There is no host-specific module table.
- `mod_mock` modules: `actuator.mock` and `feedback.mock` with plant parameters (deadband, saturation, optional one-tick delay, seeded encoder noise), `imu.mock` on the shared IMU state and calibration codec, `fusion.mock`, the real `controller.cascade_pid`, and `actuator.servo_pwm` over a simulated 8-channel / 4-timer LEDC backend. vdev does not register `imu.bno055`, `actuator.pwm_dir` or `feedback.quadrature`.
- Aux controllers (see [Aux controllers](#aux-controllers)): `bus.sim`, `link.aux` and the aux raw-I/O types `actuator.aux_pwm_dir`, `feedback.aux_quadrature` and `actuator.aux_servo_pwm`.
- The link settings, the trial, its timeout and LINK_CONFIRM, stored in the state directory like on a device.
- Core v13, time v1 and diagnostics v4. CPU load reports 255 (unavailable). Diagnostics use fixed 254-slot identities and a bounded record queue; control loops never allocate them.
- Time requests use the shared codecs, take RX time at dispatch, and patch TX time and CRC when their queued write begins. Malformed time requests are dropped and counted. See the [time contract](../../docs/protocol/time.md).
- Native real-time guard violations in loop, controller and mock ticks are counted and reported on stderr. Safe mode starts no loop threads.

## Aux controllers

vdev registers `bus.sim`, the simulated aux bus ([mod_bus](../../firmware/components/mod_bus/README.md)): each `link.aux` node on it gets a simulated aux, the aux firmware's own common code on a built-in ESP32-S3-like board (GPIO 1..18). The node and the aux types (`actuator.aux_pwm_dir`, `feedback.aux_quadrature`, `actuator.aux_servo_pwm`; [mod_aux_link](../../firmware/components/mod_aux_link/README.md)) run as on a device. `bus.sim`'s `present_mask` makes an aux vanish and come back freshly booted, and `loss_permille` drops exchanges. Both sides report vdev's own firmware version, so the link comes up.

The simulated peers exchange aux link v3 and use a matching simulated
board ID and hash. Set a `unit` for each motor, encoder and servo, and
an `ledc_timer` for each servo. A combined controller takes both
`motor_unit` and `encoder_unit`.

A plant thread (`src/aux_plant.cpp`, 1 kHz) moves the encoders: on each simulated aux the k-th encoder channel follows the k-th motor channel, in channel order (the order the aux instances started, which is layout order; a channel the aux opened and then closed keeps its place), as a first-order motor of 2880 counts/s at full duty (2 rev/s at 1440 counts/rev) and a 0.1 s time constant. A count the plant did not write (a freshly booted aux) restarts it from that count, at rest. Servo pulses have no plant. The host suite's `host-aux` (`host/test/aux_smoke.py`) drives it end to end.

`controller.aux_cascade_pid` uses a combined motor and encoder channel.
Its encoder follows that channel's own motor and the aux's simulated
control deadlines run between bus exchanges. This lets the same plant
exercise the controller over a slower I2C connection.

vdev links the shared motor logic for the aux types, so it also has `actuator.pwm_dir`'s and `feedback.quadrature`'s factories, which fail (`src/motor_hw_sim.cpp`); vdev does not register those two types.

## Transport

One client owns the device at a time; extra TCP connections are closed. A PTY keeps its slave open across CLI invocations and reboots.

A PTY carries bytes whatever its rate is, and has no pins. vdev therefore drops every byte in both directions while the client's termios rate is not the running `link.baud`, or the running pins are not the ones the simulated wires are on (43/44 at start; the scenario `wires` moves them). Over TCP the link settings work and change nothing about the traffic.

Command, diag and time replies have a two-second drain deadline from enqueue. A failed TCP drain closes the connection and cancels a pending reboot. A failed PTY drain drops queued replies and effects but keeps the master, so a new client can reconnect. Idle PTY streams may wait for a reader; their queues stay bounded and newer status samples replace pending ones. Slow streams use latest-wins queueing; stream coalescing compares the channel, so one group never replaces another group or the status stream.

REBOOT writes its reply before the core is rebuilt; loops, boot clock and diagnostics then reset. Over TCP, vdev then disconnects gracefully: it sends FIN, discards further input (frames pipelined behind REBOOT are lost, as on a device) and closes when the client closes or after one second. A new client can connect during that second. A plain close with unread input would send RST, which on Windows discards the client's unread reply.

## Scenario controls

These are native test controls, not wire operations; without the options below vdev behaves normally.

`--safe-mode` seeds the crash counter before boot so the real core enters safe mode. `--scenario-file PATH` polls a local control file. Replace its content with one line, `<sequence> <action>`, using an increasing unsigned sequence; an already consumed sequence is ignored. For example, write `1 fault`, then replace it with `2 fault-clear`. Each accepted line prints `SCENARIO`.

| Action | Effect |
|---|---|
| `fault`, `fault-clear` | Raise/clear the real `core.LoopStalled` condition for loop 0; acknowledgement still uses the real core service |
| `stall`, `resume` | Stop/resume transport RX/TX while the core keeps running |
| `slow N` | Delay ordinary core/diag request dispatch by 0..1000 ms; fast DISARM and time/status keep running; at most four delayed requests per peer |
| `reboot` | Rebuild the core, closing TCP or retaining the PTY and emitting Boot |
| `drop-config-reply N` | Suppress the Nth following CMD_CONFIG reply after the real mutation, once (0 disables, maximum 32) |
| `drop-disarm N` | Ignore the next N fast DISARM requests, including their replies (maximum 32) |
| `drop-arm-reply N` | Suppress the Nth following ARM reply after applying the real operation, once (maximum 32) |
| `drop-reboot N` | Ignore the next N SYSTEM REBOOT requests: neither applied nor answered (maximum 32) |
| `drop-action-reply N` | Suppress the Nth following ACTION RUN reply after the action ran, once (maximum 32) |
| `drop-confirm N` | Ignore the next N LINK_CONFIRM requests: neither applied nor answered (maximum 32) |
| `drop-confirm-reply N` | Suppress the Nth following LINK_CONFIRM reply after applying it, once (maximum 32) |
| `wires TX RX` | Move the simulated wires of a PTY to these GPIOs |
| `loop-stall LOOP MS` | Stall one tick of a running loop for 1..10000 ms (the bench stall, without its wire gate), so its sources age |
| `stats` | Write `PATH.stats`: received prefix/value command-frame counts, fast DISARM, REBOOT, ACTION RUN and LINK_CONFIRM request counts, configured command group IDs/loops/widths |
| `aux-outputs NODE` | Write the PWM magnitude and driver enable of each of the first two open simulated aux channels to `PATH.stats`, one channel per line |

The `stats` counters let GUI tests prove they sent no input value frames and did not adopt another owner's groups. The GUI scenario runner `host/gui/tests/scenarios.py` creates isolated temporary state and control files and never sends these injections to a supplied physical endpoint; see [GUI screenshots and backend checks](../gui/README.md).

## Persistence and crashes

Only one process can own a state directory; an OS-level lock is released on exit. `kv/<namespace>.<key>.blob` holds each KV blob, written through the native [file store](../../firmware/components/core_os/README.md) by flushed temporary file and atomic replace. Temporary files left by a kill are ignored. The core's A/B generation commit preserves the previous complete configuration if the process dies mid-save. This models process termination and host filesystem durability, not a physical storage device on power loss.

`boot.state` stores the crash counter and a running marker with version and checksum. A kill or abort without orderly shutdown, including Windows `TerminateProcess` in test cleanup, counts as a crash on the next start; three consecutive crash resets enter safe mode, and the 30-second clear timer updates the file too. SIGINT and SIGTERM shut down cleanly on Linux. REBOOT and EXIT_SAFE_MODE are not crashes. Do not delete or edit `boot.state` while vdev runs; malformed boot metadata fails startup.

Without a state directory attached, native unit tests keep the in-memory store with its deterministic failed and torn-write injection.

## OTA simulation

The real core OTA service runs on a native two-slot backend. `ota.bin` in the state directory stores checked slot and build identities and boot state. A fresh baseline uses the compiled source build ID, zero-extended to the simulated full hash. A candidate's descriptor supplies its simulated identity and version, while GET_INFO keeps the `-vdev` suffix so hardware-only preflights still refuse.

FINISH only prepares; an explicit SYSTEM REBOOT commits after its reply is written. While that after-reply action is queued, later core commands get `Busy/StagingBusy`; fast DISARM and time stay available. A failed drain or cancelled queue cannot commit, and a failed select keeps the service gated for STATUS-based recovery. Pending boot, confirmation and next-reset rollback survive soft and process restarts; uploaded bytes and handles do not. Corrupt metadata fails closed. See the [OTA simulator notes](../../docs/protocol/ota.md#partition-table-and-simulator) and the [host OTA campaign](../README.md).

## Desktop timing

On Windows, vdev requests 1 ms timer resolution before starting the core and releases it after all core threads stop; startup fails if Windows refuses. This keeps coarse default waits from dominating short loop periods but does not make scheduling real-time. Period accounting, overruns and all control and safety rules are unchanged.

Native scheduling jitters more than a board. Use slower loop rates for desktop arming tests (for example 100 Hz); host integration runs testgen at 50 Hz, and deterministic native tests cover exact timing.

## Limits

vdev cannot make a UART fail to open on a link. It cannot establish ESP image execution, eFuse compatibility, flash timing or power-loss behavior, and a native BenchStall exercises the monitor but not the Task WDT panic reset. Those checks need the bare board; see the [bench instructions](../../docs/bench.md).
