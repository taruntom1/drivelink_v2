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
- **COM4** is the ESP32-S3 native USB port; the firmware console is disabled,
  and the cable carries [JTAG](#jtag) and USB flashing.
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
- **Native USB and reboots.** Native USB (`USB-Serial-JTAG`) control-line
  transitions can reset the ESP (reset reason 11, `ESP_RST_USB`). After any USB
  flash/JTAG reset, establish readiness with GET_INFO before cleanup mutations.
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

## HIL pin approval

The A3 runner may drive inventory GPIOs explicitly declared unconnected after
it acquires the shared bench lock and verifies the matching board is clean and
disarmed. The inventory must declare an unloaded bench with the driver supply
and motor off. Resolve every test GPIO from that inventory. The inventory
loader refuses the GPIOs that are not module pins of the S3 devkit
([its pin table](boards/esp32s3_devkit.md): 19–20, 22–37 and 43–44). Direct pin tests
still require per-run approval. Wired harness approval starts with Phase C
qualification. During A3 validation, obtain per-run pin approval before
driving any outputs.

## HIL runner and recovery

The runner, direct bench pytest and `wsl_serial.py run` share the primary Git
checkout’s `build/hil/bench.lock`. Set `DRIVELINK_BENCH_LOCK` to the same
absolute path for separate clones. Smoke scripts that call the shared
`preflight` on a physical board, and `bench_fw.py` flashes, refuse while
another live process owns that lock. They accept the runner's pytest children
and the command a `wsl_serial.py run` lends the adapter to. `bench_fw.py`
holds the lock while it flashes. GUI bench tests fail, rather than skip, when
the lock file or a recovery record is present. `hil.py lock` displays the
owner and `hil.py unlock` only clears a provably stale owner. A recovery
record survives stale-lock takeover.

The runner builds the main image in `firmware/targets/esp32s3/` with
`bench_fw.py` and replaces only the verified active app slot. It checks the
device identity, production partition table and OTA
select data before an app write. `bench_fw.py hil-app` builds the UART test
app for this path. Its default standalone partition layout is unsuitable
for a whole-image flash over DriveLink’s production layout.

Run folders sit beside the lock, in the primary checkout’s
`build/hil/<run-id>/`, so removing a worktree does not remove them. Retain
the run folders referenced by the hardware log. The report holds every attempt
and points to pytest output, JUnit XML, stack captures, and bounded CLI
transcripts. The run's summary line and drafted log row count the tests that
passed only after a rerun; such a run still exits 0.
The stack floor is more than 1,024 free bytes. The normal and guarded S3 builds
report stack marks through `task-stats` on the DriveLink connection. Commit both maps in the HIL stack baseline
with their run IDs in the hardware log. An empty map allows baseline
collection and still applies the absolute floor. A seeded map additionally
allows a decrease of up to 256 bytes.

A pending recovery record (`build/hil/bench-recovery.json` next to the lock)
blocks every later run, direct bench pytest, lend, `preflight` and every
`bench_fw.py` image except `normal`. The record notes whether any write or
test could have changed the board. Before restoring, the runner sends DISARM;
a latched fault does not block the normal-image flash, whose reboot clears it.

If restoration fails, keep the board unloaded and follow the printed
`hil.py recover RUN` command. It revalidates the saved board and image before
restoring normal firmware and checking the layout. If one test left its
layout recovery record, the runner uses that record to remove only the
test’s known temporary instances and restore its settings. Reconcile any
remaining edits using the printed test recovery instructions before
retrying recovery. When no write or test began and the board still runs its
preflight app, slot and saved layout, the runner and `recover` clear the
record without flashing and report that normal firmware was not restored.

If `recover` cannot finish, for example because the flash tool is unavailable
or a full `bench_fw.py normal` flash moved the boot slot, restore by hand:

1. Flash normal firmware with `python tools/bench_fw.py normal`.
2. Compare `drivelink-cli info`, `instances` and the settings with the run's
   `snapshot.json`. To restore them, copy the file and run
   `python host/test/aux_bus_bench.py --cli <cli> --endpoint serial://COM3 --restore <copy>`
   (it deletes the file it restores from).
3. Confirm the board is disarmed and that `drivelink-cli --endpoint serial://COM3 bench-crash`
   is refused (exit 5).
4. Only then delete `bench-recovery.json`, and record the manual recovery in
   the hardware log.

## Scheduled Windows bench

The private [control repository](https://github.com/drivelinkorg/drivelink-hil-ops)
owns the self-hosted workflow and service setup. Register the Windows runner
with that repository as a non-admin service and label it `drivelink-bench`.
Grant write access only to the bench maintainers and read access to artifact
readers. Keep the publisher App installed only on the public DriveLink repo.
Its private key belongs in the private Actions secret used by the hosted
publisher job.

Set `DRIVELINK_BENCH_LOCK` to the same absolute path for the service and all
manual tools on the bench PC. Set `DRIVELINK_BENCH_INVENTORY` for the service
to the verified inventory outside the source checkout. The service and manual
operators need permission to use the shared lock and recovery directory.
Verify the protocol USB identity (and aux console if used), the board ID, the required
GPIO roles and the unloaded equipment under the service account. Use the
[inventory template](bench.example.toml) for the file format.

The workflow retains the bench source checkout beside the shared run folders.
Keep it with the run evidence if a recovery record exists, since the printed
command references that checkout and its host binaries. Recover the board
before another run changes the checkout. Acquire the same lock from manual
processes. A scheduled attempt that encounters a live owner records
`Skipped: bench busy` before host validation or port access.

Dispatch `hil.yml` from the control repo default branch and put the DriveLink
branch name and reviewed full SHA into the `ref` and `sha` inputs. Keep
`HIL_NIGHTLY_ENABLED` unset until the [B1 qualification](../plans/hil_automation/phase-b1.md)
and dispatch checks pass. Once enabled, scheduled runs resolve the protected
`main` tip at 04:17 IST (`hil_automation` until it was promoted with
`aux_controller` on 2026-12-10). The private Actions run stores the
evidence. A matching public PR gets the SHA, counts, reruns and restore status.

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
uses two S3 devkits and jumpers. Use the normal DriveLink image on COM3 and the
[S3 aux image](../aux_controller/targets/esp32s3/README.md) on COM5. Record
the main and aux builds and the wiring. Obtain approval for the outputs
before any flash or stimulus.

1. Disconnect GPIO4–5 and GPIO10–15 on DriveLink and leave the driver supply
   off. Run `python host/test/aux_hil_bench.py --cli <cli> --case bare --out build/hil/bare`.
   The runner checks both Phase 5c layouts and captures the COM5 aux console if passed.
   For an already confirmed disconnected board, `--confirm-bare-board`
   allows a run without an interactive terminal.
2. Power down and verify continuity one line at a time in both directions,
   with no shorts between signals. Join GND, GPIO10 CS, GPIO11 MOSI, GPIO12
   SCLK, GPIO13 MISO, GPIO4 SDA and GPIO5 SCL between boards. Leave the
   inter-board BOOT0 and reset unconnected. The aux uses GPIO1 PWM,
   GPIO2 DIR, GPIO6/7 encoder, GPIO8 servo PWM and GPIO14 driver enable.
   Keep the outputs unloaded for Phase 7.
3. Flash the COM5 SPI image and run the cases for SPI at 10 MHz on the
   1 kHz real-time loop. For the jumper-only I2C gate use a matched
   100 kHz main/aux clock and a 50 Hz loop. The stock runner and aux
   build assume 400 kHz, so use the matching diagnostic build and
   runner settings for this gate and record both. Strap GPIO15/16 low
   for `0x28` and GPIO15 high / GPIO16
   low for `0x29`, sampled at aux boot. Keep the harness connected when
   changing images. Use the board reset button when the runner calls for
   an aux reset.

Run one case at a time from a terminal. Use a new output directory for
each case, address, and repeat. For example:

```powershell
python host/test/aux_hil_bench.py --cli <cli> --transport spi --case steady --out build/hil/spi-steady
python -m unittest discover -s host/test -p 'test_aux*bench.py'
```

| Cases | Procedure and evidence |
|---|---|
| `steady` | Both buses. Let the counters accumulate 10,000 clean exchanges after START. |
| `hello`, `reset`, `reject` | Both buses. Start with the active bus isolated for `hello` and `reject`. Retain HELLO's board ID and table hash, the explicit unit assignments, and the diagnostic tick captures and arguments. |
| `servo`, `watchdog` | Both buses. Use a digital pad probe for unloaded 50 Hz outputs. Record command pulses and the fallback after DISARM and watchdog in both servo modes. On SPI, verify PWM and enable stay off until explicit re-arm and a fresh command. |
| `link-loss`, `request-cut` | Both buses. Hold the stimulus while verifying the fault and interlock. For SPI request interruption, leave CS, SCLK and MISO connected. |
| `sda-held`, `scl-held`, `i2c-abort` | Record held-line masks, diagnostic counts and cyclic recovery. For the missing-response trial, hold the aux in reset and save its abort, clear and reopen counts. |
| `peer` | Poll the other address as absent for each strap. Retain the baseline counts and healthy node state across multiple reply windows. |
| `agent`, unloaded ROS | Use [WSL serial lending](#the-board-through-the-agent-wsl) to expose `bench`. For unloaded SPI ROS, verify joint-state publication, zero velocity command and disarm on teardown. Return COM3 to Windows. |

For `agent`, use the CLI through the agent with device `bench`. Write
`remote.json` with the unwrapped `data` from `info` as `info`,
`instances` as `instances`, and `diag-entries` with the link cut and
after recovery as `cut_diagnostics` and `ready_diagnostics`. Do the cut
while DriveLink is disarmed. The main device identity and the aux instances
must agree with the serial run.

### Auxiliary controller Phase 8c

With both devkits bare, the existing harness verified and the driver
supply off, obtain approval to flash and use the aux PWM/DIR and encoder
pins from the Phase 7 setup. Run `aux_hil_bench.py --case closed-loop`
per transport and stack size (`--stack-bytes 4096`, then `--stack-bytes 3072`)
with separate evidence directories. SPI uses 10 MHz at 1 kHz. The disarmed
I2C repeat uses a matched 100 kHz aux image and a 50 Hz loop. The packed
full-telemetry reservation exceeds the half-period ARM budget at that rate.

The smoke stays disarmed, checks gain acknowledgement, changes the aux
rate from 500 Hz to 1 kHz and basic telemetry to full, then verifies a
clean window of at least 10,000 exchanges at zero duty. Use a normal
DriveLink image. The runner reads main task stacks via `cli task-stats`
(`GetTaskStats`) and records COM5 timing while COM3 carries the test protocol.
The link loop needs more than 1 KiB free. The runner restores the saved layout.
Back up and restore the firmware images. The
[Phase 12 powered gate](../plans/hardware-checklist.md#powered-closed-loop-acceptance-phase-12)
covers the remaining motion tests.

### Auxiliary controller Phase 12 and equipment follow-up

Use the [RP2350 fixture checklist](../plans/hardware-checklist.md#three-microcontroller-digital-fixture-phase-12)
for raw capture and controlled faults after Phase 11. Capture cyclic and
packed frames and the complete I2C HELLO, safe output and watchdog timing,
the lost-zero reversal, clear clocks and STOP under each I2C fault, and
a malformed reply before a healthy peer reply. Verify the fixture's
timing and clean pass-through before fault injection.

For the [equipment-dependent follow-up](../plans/hardware-checklist.md#aux-equipment-dependent-follow-up),
use external pull-ups for the 400 kHz I2C retest. Use a current-limited
supply, a secured unloaded motor and a hardware cutoff for powered
motor or ROS checks. Supply `--motor-settings <json>` with measured
`counts_per_rev` after 4× decoding, `gear_ratio` and commissioned
`vel_kp`, `vel_ki` and `pos_kp`. The standalone motor check allows
zero position gain. For the powered ROS check, run the existing
`host/test/ros_command_check.py` on WSL against `--device bench --joint
aux_joint=hil_pid --velocity 1 --duty-cap 0.2 --report <run>/remote.json`.
Use its first-run procedure and record disarm during teardown.

For electrical cases the runner writes `wave-template.json`. Save the
instrument export in the run directory and fill out its measurements in
`wave.json`, with the export's relative name in `trace`. When evidence
is still being analyzed after cleanup, the verdict stays pending. Run
`python host/test/aux_hil_bench.py --review <run>` to validate the added
waveform without opening any serial port. Each run writes `report.json`
with the settings, verdict and evidence paths. Phase 7 records the
two-board results in the hardware log while the electrical portions
remain pending in the full-case reports.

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
at 0). `motor_smoke.py`'s pool and frequency checks use 1, 2, 10–18, 21, 39–42 and 47. Each
module names its unit (MCPWM, PCNT and LEDC from 0; the smokes set them). Avoid
the strapping pins 0, 3, 45, 46, which layout validation refuses as outputs
(`PinUnsafeAtReset`; an encoder may use them), the example IMU's I2C 8/9, and
38/48 (RGB LED on some boards).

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

## STM32H723 bare-board checks

Reference procedure for bare-board verification of the WeAct MiniSTM32H723 V1.2
target ([target README](../firmware/targets/stm32h723/README.md)):

- **Programmer & lock:** Set `DRIVELINK_STM32_PROGRAMMER_CLI` (or pass
  `--programmer` / have `STM32_Programmer_CLI` on `PATH` or under
  `%ProgramFiles%`). `tools/bench_fw.py h723` holds a separate
  `bench-h723.lock` so ESP32-S3 HIL runs are not blocked (D-53).
- **Option bytes (D-77):** Read-only check via
  `python tools/bench_fw.py h723 --read-option-bytes`. Never write option bytes
  without explicit user approval. Expected defaults: `RDP=0xAA` (Level 0),
  `TCM_AXI_SHARED=0x0` (64 KB ITCM / 320 KB AXI), `CPU_FREQ_BOOST=0x0`,
  `IWDG1_SW=0x1`, `BOOT_CM7_ADD0=0x8000000`, `BOOT_CM7_ADD1=0x1FF00000`.
- **Entering ROM DFU:** Hold `BOOT0` while pressing `NRST`, or hold user key K1
  (`PC13`) for `>= 2 s` (`DfuArming` 10 Hz blink on `PE3` -> software request +
  `NVIC_SystemReset()` -> loader jumps to `0x1FF09800` before starting `IWDG1`).
  Release `BOOT0` before `--start` so the loader's non-reset normalization reboot
  enters flash instead of re-entering ROM DFU.
- **Flash & reset modes:**
  - `python tools/bench_fw.py h723 --loader-only --erase-all --start` (wipes chip
    so Sector 1 is blank; expects 2-blink `LoaderNoValidApp` on `PE3`).
  - `python tools/bench_fw.py h723 --erase --start` (erases chip, flashes loader
    + app, starts via `-s 0x08000000`; loader normalizes ROM state via
    `NVIC_SystemReset()`; expects 1 Hz `HealthyHeartbeat` and clean `GPIOA->MODER`).
  - `python tools/bench_fw.py h723 --app-only --erase --no-start` followed by
    physical `NRST` (erases only sectors 1–7, leaving sector-0 loader intact;
    expects 1 Hz `HealthyHeartbeat`).
- **Power-cycle, fault & DFU persistence:**
  - USB unplug/replug confirms `HealthyHeartbeat` with no false crash code after
    POR (`SRAM4` ECC guard).
  - With an M6 app, short K1 press (`50..1500 ms`) executes `UDF #0` -> 7-blink
    `CrashUsageFault` shown for that boot and cleared on next `NRST`.
  - Long K1 hold (`>= 2 s`) enters ROM DFU and stays enumerated past the ~4 s
    `IWDG1` timeout (confirm `--read-option-bytes` succeeds after >= 5 s).
  - Leave the board running `HealthyHeartbeat` and log runs in
    [plans/hardware-log.md](../plans/hardware-log.md) and
    [plans/hardware-checklist.md](../plans/hardware-checklist.md).


### M7a CDC and startup recovery

Use the unloaded H723 bench and its existing approval and lock procedure.
Flash both M7a images first. Confirm the normal firmware starts, and verify
the Windows COM port's VID/PID, board product string and full 24-digit
UID. Run `python firmware/test/uart_comm/smoke_h723_cdc.py --port COMn --uid
<expected-uid>` under the H723 lock. Record all 100 pings and the RTT baseline.
Repeat after a host-side bus reset. On the scope or OS capture, verify that
a partial request and any pending reply at reset do not carry across it.
DTR remains clear during the smoke test.

Each injection lives in a separate CMake build directory. From ROM DFU,
use `python tools/bench_fw.py h723 --app-only --erase --startup-test fault`
and then repeat with `--startup-test hang`. Fault expects seven blinks
(UsageFault). Hang expects eight (watchdog). Both must stop retrying after
three attempts and hold. Confirm NRST starts another set of attempts and
long K1 enters DFU from the hold. Use BOOT0 plus NRST to recover if needed.
Finish by flashing `--app-only --erase` with the normal build, checking cold
boot, then startup on USB power without a host and the CDC smoke after
reconnecting. Record stack marks from the debug build's `runtime_stats`
using SWD if available, or defer the measurement to M7c's structured reads.
Record actual results in the hardware log.
