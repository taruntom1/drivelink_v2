# Bench board

Reference for bench setup and recovery. See the [board state](../plans/hardware-checklist.md#board-state),
[hardware checklist](../plans/hardware-checklist.md) and [run log](../plans/hardware-log.md).
Build, flash and bench-build commands are in the [development guide](development.md).

## The board

- ESP32-S3 (QFN56 rev 0.2, 8 MB PSRAM, 16 MB flash) with the dual-slot OTA
  partition table. The latest BNO055 run used SDA 41 and SCL 42. Check the
  [board state](../plans/hardware-checklist.md#board-state) before using the bench.

## Ports on this PC

- **COM3** is the CH343 adapter on UART0 (GPIO43/44). It carries the protocol and
  also flashes the board through DTR/RTS.
- **COM4** is the native USB port, the console. The same cable carries [JTAG](#jtag).
- **COM5** is the CH343 adapter of the second devkit (`1cdbd446eba8`), the
  aux for the aux controller's bring-up. It runs the
  [S3 aux target](../aux_controller/targets/esp32s3/README.md): flash it and
  read its console (boot log and stats lines, 115200) through COM5. Its board
  files use GPIO 10-13 (SPI) and 4/5 (I2C), DriveLink's bench pins for its
  aux buses.

## The board through the agent (WSL)

`drivelink-agent` is Linux only. To put the board behind it, lend COM3's
adapter to WSL with `tools/wsl_serial.py` (one-time setup: `usbipd bind` in an
admin shell and the `dialout` group in WSL; see
[development.md](development.md), "Serial adapter in WSL"). `run` attaches it
(it shows up as `/dev/ttyACM0`), runs the command and always gives it back:

```
python tools/wsl_serial.py run -- wsl.exe --exec bash -c 'drivelink-agent --port 47620 --token <token> --device "bench=serial://$DRIVELINK_WSL_TTY@921600"'
```

Windows reaches the agent at `127.0.0.1:47620` (WSL forwards localhost).
While it is attached, COM3 is gone from Windows. Stop the agent (Ctrl+C) to
give the adapter back before flashing or a direct check. The GUI's PC check
`gui_remote_tests benchRemote` (`DRIVELINK_GUI_BENCH_AGENT=127.0.0.1:47620`,
`_TOKEN`, `_DEVICE=bench`, `_CLI=<drivelink-cli.exe>`) runs against it and
writes nothing to the board. Over serial the agent keeps the port across a
REBOOT, so its Boot path runs here (a TCP vdev looks like device loss).

### The agent package in WSL (H3c)

The Ubuntu-26.04 distro runs systemd, so the packaged agent runs there as a
service. `host/test/deploy_check.py` installs the `build/deb/` packages (after
the `deb` check). It adds the board through the udev name and
`drivelink-agent --list-ports`, checks that an upgrade leaves the service's
MainPID alone, then removes and purges. It needs root, given with
`wsl -u root`; the user approved that for this check on 2026-11-20. Run it
through `wsl_serial.py run`, which attaches the CH343 for the run and always
gives it back:

```
python tools/wsl_serial.py run -- wsl.exe -d Ubuntu-26.04 -u root --cd <repo> --exec python3 host/test/deploy_check.py --debs build/deb --phase all
```

`--endpoint vdev` is the same run without the board (the installed vdev as
the device). The CH343 shows up as `/dev/drivelink/<USB serial>` and also as
`/dev/ttyACM0`. It only reads (`info`, `status`); the agent DISARMs the board
when it opens it and when it stops. The check needs a distro without
`drivelink-agent` installed and leaves none behind.

### Finding the agent (mDNS)

An agent bound to a LAN address advertises itself (`_drivelink._tcp`); one
bound to `127.0.0.1`, as above, never does. In WSL that needs mirrored
networking (`networkingMode=Mirrored` in `%USERPROFILE%\.wslconfig`, then
`wsl --shutdown`), so WSL holds the PC's LAN address; the agent then shares
UDP 5353 with Windows' own mDNS. `drivelink-cli agent-browse` inside WSL finds
it, and so do other machines on the LAN, but the GUI on the same PC cannot:
Windows' own multicast never reaches mirrored WSL, and Windows reaches the
agent's LAN address only with `hostAddressLoopback=true` and a Hyper-V
firewall rule. On one PC, bind the agent to `127.0.0.1` and type
`127.0.0.1:47620`. Mirrored mode keeps the localhost
forwarding `benchRemote` uses. `gui_remote_tests benchDiscovery`
(`DRIVELINK_GUI_BENCH_DISCOVER=<instance>`, `_TOKEN`, `_DEVICE`) is the check
for a GUI on another machine than the agent.

## Serial traps

- **First open resets the board.** The first time the adapter's port is opened
  after a flash, the board resets and the first command is lost.
  `smoke_protocol_firmware.py` retries its first query for this reason.
- **Windows serial in `libdrivelink`.** Asio's `flow_control(none)` reasserts
  DTR/RTS and resets the board, so keep the bootstrap lines that `open()` leaves
  disabled. A native Win32 `AccessDenied` or `FileNotFound` at reopen is retried
  before any request is sent.
- **Status backlog.** On Windows over the CH343, each new CLI process reads queued
  status frames, not the newest one, so a check that polls `status` sees device
  events late. Judge timing from device data (timestamps, overrun counts), as
  `motor_smoke.py --stall` does. Never time anything with host clocks over the
  CH343.
- **Console and reboots.** Close a COM4 console capture before a cleanup reboot.
  Native USB control-line transitions can reset the ESP (reset reason 11,
  `ESP_RST_USB`). Configure DTR/RTS inactive before opening; after closing,
  establish readiness with GET_INFO before cleanup mutations. The affinity
  smoke does this explicitly; it never retries an uncertain mutation.
- The host PC bugchecked (0xD1) once during an F5a-2 run on the CH343; the rerun
  passed. Rerun once before suspecting the firmware.

## JTAG

Use `python tools/jtag.py` ([commands](development.md#jtag-debugging-toolsjtagpy)).

**Rules**

- **Cut motor power or DISARM first.** A halt stops control and safety code, but
  the PWM outputs keep their last value. The tool warns; it does not check.
- **Reboot before arming.** OpenOCD turns all watchdogs off at the first halt and
  they stay off until a reset.
- **Check that nobody else uses the board** (a GUI or CLI on COM3, another
  session) before attaching: a halt freezes their link too.
- **Agents.** While the board is bare, an agent may attach, halt, read and resume
  without asking. It asks before writing memory or registers, calling functions,
  or resetting through JTAG, and before any session once a motor or sensor is
  attached.

**Traps**

- **Use `tools/jtag/openocd.cfg`, not `board/esp32s3-builtin.cfg`.** The stock
  config resets the board when GDB attaches (memory protection is on) and leaves
  it halted when GDB leaves.
- **Resume on `gdb-detach`, never `gdb-end`.** `gdb-end` comes at every stop. A
  resume there ran a core behind GDB's back and, once, left the firmware stuck in
  `esp_timer`'s list with no watchdog to recover it.
- **Port 3333** can be reserved by Hyper-V (`netsh interface ipv4 show
  excludedportrange tcp`), so the tool uses 23333 and 23334.
- **The first GDB connection** to a new OpenOCD mixes up task names and registers.
  The tool makes a throwaway connection first.
- **Don't `stepi` the idle task**: a step of `waiti` fails and GDB hangs.
- **`xtensa-esp32s3-elf-gdb.exe` is a wrapper.** Killing it leaves the real GDB
  running; end the process tree.
- **Overruns are expected.** A one-shot command costs about 45 ms of halt (45
  overruns at 1 kHz), plus every stop.

## Smoke scripts

- `firmware/test/uart_comm/smoke_protocol_firmware.py`: diag v3 and time v1 on the
  main firmware. It creates no instance.
- `firmware/test/uart_comm/smoke_core_firmware.py`: the core with mock instances,
  which it removes again. `--safe-mode` needs a `CONFIG_CORE_BENCH_CRASH=y` build;
  flash the normal firmware again afterwards.
- `host/test/hardware_smoke.py`: the same through the CLI. It refuses to run with
  pending edits, and restores the layout and rates it found.
- The module smokes (`motor_smoke.py`, `imu_smoke.py`, `capture_smoke.py`,
  `testgen_smoke.py`, `ota_smoke.py`, `loop_affinity_smoke.py`, `time_smoke.py`)
  are described in [host/README.md](../host/README.md). Every one restores the
  layout and settings it found.

## Auxiliary controller Phase 7

The [Phase 7 checklist](../plans/hardware-checklist.md#aux-bus-bring-up-phase-5c-and-7)
requires two S3 devkits and raw wire captures. Use the normal DriveLink
image on COM3, its native USB console on COM4, and the
[S3 aux image](../aux_controller/targets/esp32s3/README.md) on COM5. Record
the main and aux builds and the wiring. Obtain approval for the outputs
before any flash or stimulus.

1. Disconnect GPIO4–5 and GPIO10–15 on DriveLink and leave the driver supply
   off. Run `python host/test/aux_hil_bench.py --cli <cli> --case bare --out build/hil/bare`.
   The runner checks both Phase 5c layouts and captures COM4 during each.
   For an already confirmed disconnected board, `--confirm-bare-board`
   allows a run without an interactive terminal.
2. Power down and verify continuity one line at a time in both directions,
   with no shorts between signals. Join GND, GPIO10 CS, GPIO11 MOSI, GPIO12
   SCLK, GPIO13 MISO, GPIO4 SDA and GPIO5 SCL between boards. Use external
   board pull-ups for 400 kHz I2C. Leave the inter-board BOOT0 and reset
   unconnected. The aux's GPIO14 is the **motor driver enable**, with its
   own pull-down. The aux uses GPIO1 PWM, 2 DIR, 6/7 encoder and 8 unloaded
   servo PWM. Leave the motor supply off except for the motor and ROS
   cases. Use a current-limited supply, an unloaded secured motor and a
   hardware cutoff for those cases.
3. Flash the COM5 SPI image and run the cases for SPI at 10 MHz on the
   1 kHz real-time loop. Flash the COM5 I2C image for the 400 kHz I2C runs
   at 100 Hz. Strap GPIO15/16 low for `0x28` and GPIO15 high / GPIO16
   low for `0x29`, sampled at aux boot. Keep the harness connected when
   changing images. Use the board reset button when the runner calls for
   an aux reset.

Run one case at a time from a terminal. Use a new output directory for
each case, address, and repeat. For example:

```powershell
python host/test/aux_hil_bench.py --cli <cli> --transport spi --case steady --out build/hil/spi-steady
python host/test/aux_hil_bench.py --cli <cli> --transport i2c --node 0x29 --case peer --out build/hil/i2c-29-peer
python -m unittest discover -s host/test -p 'test_aux*bench.py'
```

| Cases | Procedure and evidence |
|---|---|
| `steady` | Both buses. Let the counters accumulate 10,000 clean exchanges after START. |
| `hello`, `reset`, `reject` | Both buses. Start with the active bus isolated for `hello` and `reject`. Capture cyclic and packed transfers, and time HELLO from its first request to its complete response. Keep the passing `hello` directory and pass it as `--baseline` to `reset` and `reject`. The runner records device-side ticks and notices without using Windows serial latency as a timing measurement. |
| `servo` | Both buses, once with `--servo-mode stop_pwm` and once with `--servo-mode hold_park`. Record the unloaded 50 Hz PWM during command and disarm. Repeat the watchdog case with each servo mode for the lost-link fallback. |
| `link-loss`, `request-cut`, `watchdog` | Both buses. Apply the indicated stimulus after GO, and hold it until the runner verifies the fault and interlock. SPI request-cut leaves CS, SCLK and MISO connected. Measure the last valid request to safe outputs and decode the first replies for the SPI watchdog flag lag. The SPI watchdog case also captures the interval before and after an explicit re-arm, with motor supply off. |
| `reversal` | SPI, motor power off. Use a triggered fixture to suppress the zero-duty cyclic command between opposite requests during the square-wave trial. Decode enough frames to show that the aux missed the zero command. Measure the zero PWM interval before DIR changes. |
| `sda-held`, `sda-release`, `scl-held`, `i2c-abort` | I2C. Use an open-drain fixture and scope. Capture both lines, the end of the fault and the first valid cyclic traffic. For held-line tests, count pulses and look for STOP while the line is held. For `sda-release`, count clear clocks before the STOP SCL edge. Measure the longest individual clear attempt, or the longest transfer wait for `i2c-abort`. |
| `peer` | I2C, once per strap setting. The runner polls the other address as an absent peer and observes abort and controller-open counts across multiple reply windows. After that baseline, capture one malformed but complete reply followed by a healthy reply within the same re-creation window. Keep the physical target at the responding address. |
| `motor`, `ros` | SPI. Supply `--motor-settings <json>` with measured `counts_per_rev` after 4× decoding, `gear_ratio`, and commissioned `vel_kp`, `vel_ki` and `pos_kp`. For the standalone motor case `pos_kp` can be zero. ROS also checks position tracking and needs a commissioned position gain. The polarity probe precedes velocity control. The runner caps duty at 0.2 and velocity at 2 rad/s. |
| `agent`, `ros` | At the prompt, use [WSL serial lending](#the-board-through-the-agent-wsl) to expose `bench`. Save the remote evidence described below and stop the agent to return COM3 before continuing. |

For `agent`, use the CLI through the agent with device `bench`. Write
`remote.json` with the unwrapped `data` from `info` as `info`,
`instances` as `instances`, and `diag-entries` with the link cut and
after recovery as `cut_diagnostics` and `ready_diagnostics`. Include
`get 72:<hil_node instance>:256` after recovery as `ready_state`. Do the cut
while DriveLink is disarmed. The main device identity and the aux instances
must agree with the serial run. For `ros`, run the existing physical
`host/test/ros_command_check.py` on WSL against `--device bench --joint
aux_joint=hil_pid --velocity 1 --duty-cap 0.2 --report <run>/remote.json`.
Use its first-run procedure and record disarm during teardown.

For electrical cases the runner writes `wave-template.json`. Save the
instrument export in the run directory and fill out its measurements in
`wave.json`, with the export's relative name in `trace`. When evidence
is still being analyzed after cleanup, the verdict stays pending. Run
`python host/test/aux_hil_bench.py --review <run>` to validate the added
waveform without opening any serial port. Each run writes `report.json`
with the settings, verdict and evidence paths. Review both the device
and waveform evidence before recording a bench pass.

The runner snapshots the original saved layout before editing. If it
prints a recovery command, keep the driver supply off, return COM3 to
Windows and recover the recorded device's protocol access with NVS
preserved. Run the printed `--restore` command. After the matrix, restore
COM5 to its SPI image, verify both boards are disarmed or driving only
their configured disarmed outputs, and record the actual runs in the
[hardware log](../plans/hardware-log.md).

## Link trial

`link_probe` (built with the host tests, `host/superbuild/build/windows-mingw/test/link_probe.exe`)
runs a [link trial](protocol/core.md#link-settings-and-trial) with `libdrivelink` and
prints what it found. A rate change needs no permission; **ask before a pin change**,
which drives the new TX pin. Use normal firmware, disarmed, with nothing pending.

```
link_probe serial://COM3 --baud auto state                          # read only
link_probe serial://COM3 --baud auto trial 2000000 43 44            # confirmed
link_probe serial://COM3 --baud auto watch 115200 43 44             # left to revert, 30 s
link_probe serial://COM3 --baud auto watch 921600 17 18             # a bad pin: reverts after 120 s
link_probe serial://COM3 --baud auto trial 921600 43 44             # restore
```

`trial` must end with `OUTCOME Confirmed` and the new `BAUD`; `watch` with
`OUTCOME Unconfirmed`, then `OUTCOME Reverted` (a bad pin shows only `Reverted`).
Afterwards `state` must show `RUNNING` and `NEXT` as `921600 43 44` and `TRIAL 0`, and
the CLI must connect without `--baud`. If the board does not answer at any rate,
reset it once: a trial never survives a reset.

## Bench builds

Use `python tools/bench_fw.py bench|normal|xip|debug|ota-image` (see
[development.md](development.md#guarded-bench-builds)), never an edited normal
sdkconfig. Always restore `normal` afterwards and check that the board refuses
bench commands.

## Pins for real modules

Actuator PWM 4 / DIR 5, encoder 6 / 7 (nothing attached; pull-ups keep the count
at 0). `motor_smoke.py`'s pool and frequency checks use 1, 2, 10–18, 21, 39–42 and 47. Avoid
the strapping pins 0, 3, 45, 46, the example IMU's I2C 8/9, and 38/48 (RGB LED
on some boards).

## Stack rule

Every task keeps more than 1 KB free. Check the marks after adding a task or a
large buffer. `app_main`'s locals are large, so look at `main` after adding
anything it starts. Stack sizes: main 5632, core_cfg 6144, others 4096.

Marks with 6 loops, 12 + 12 groups and 20 mock modules (runtime settings step 2,
normal build, console): main 3552, uart_rx 2996, uart_tx 3056, diag 1728,
esp_timer 3264, core_cfg 3952 (2624 after an edit and SAVE), loops 2908 to 3080.

Marks with six actuators at six PWM frequencies, or a 5th encoder or 7th actuator
failing start (runtime settings step 3, normal build, console): main 2544,
uart_rx 2756, uart_tx 3056, diag 1788, esp_timer 3088, core_cfg 4016, loops 3064.

Latest marks (H1c normal firmware, minimum across maximum-name and affinity
observations, bytes free): main 3552, uart_rx 3028, uart_tx 3056, diag 1752,
esp_timer 3264, core_cfg 2632, core_loop_0 3136, core_loop_1 3252, temporary
core_loop_2 3168, core_loop_3 3192. F10's deeper
OTA/safety hold reached core_cfg 2064 and diag 1628. There is no OTA or time
task.
