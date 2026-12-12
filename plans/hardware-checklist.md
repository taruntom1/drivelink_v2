# Hardware checklist

Run these checks as the equipment becomes available. [Bench instructions](../docs/bench.md) cover ports, wiring and recovery. The [development guide](../docs/development.md) covers builds and guarded bench firmware. Use host tools and firmware with matching protocol versions. Use a fresh PowerShell session for each GUI command block so bench settings carry over only when you set them.

- Record each run in the [hardware log](hardware-log.md) with the build, setup and check IDs. Cite one result for multiple IDs where it meets each criterion. Retire checks after they pass and their results are logged.
- Add future deferred checks here with the command, equipment, verification and pass criteria. Dry-run the same script against vdev or the bare board with mock modules.
- Before each powered motor procedure, put the wheels off the ground, use a current-limited supply and a low duty cap, and keep a hand on the power switch. For floor bring-up, lower the wheels at the script's prompt after verifying polarity. Restore layouts, settings and normal firmware as each procedure requires.
- [HIL automation](hil_automation/status.md) is automating the checks that need no powered motor. As each one becomes automated, its entry gets an `Automated by:` line.
- Follow the [Pi setup](https://drivelinkorg.github.io/drivelink_v2/pi/prepare/) and [ROS 2 setup](https://drivelinkorg.github.io/drivelink_v2/ros/install/) for released packages. Correct the guide if a physical run exposes a difference.

## HIL Phase A1 bare-board regression

On 2026-12-08, the bare-board CLI, capture, test generator, identity,
mock motor and clock checks passed on COM3. The loop placement protocol
checks also passed. The original disarmed loops-only layout and settings
were verified after every run. A subsequent COM4 capture found at least
1,600 B free in each of the eight baseline tasks. Stack observations
with the two temporary affinity loops remain deferred because COM3 timed
out during the COM4 follow-up. See the [hardware log](hardware-log.md).

On 2026-12-08 (Phase A2), `pytest host/test/hil --target bench` passed all
13 bare normal-image tests on COM3 without `--confirm-pins` and reported 32
tests deferred (pin-driving checks awaiting approval, `bench` and `hil-app`
image checks, COM4 `console`-tag bench affinity check, and OTA binary checks).

Run the scripts from `host/test/` with `--cli <cli>`, using
`--endpoint serial://COM3` unless noted. Verify the original layout and
settings after each run and log the script's PASS output.

| Deferred check | Equipment and pass criteria |
|---|---|
| `loop_affinity_smoke --stacks` | Working DriveLink connection. Every required task, including the two temporary loops, has more than 1 KiB free. |
| `imu_smoke --modules real --missing-sensor --sda 8 --scl 9` | User approval and GPIO 8/9 disconnected. InitFailed appears and ARM is refused. |
| `aux_bus_bench --confirm-bare-board` and `aux_hil_bench --case bare --confirm-bare-board --out <new-directory>` | User approval and GPIO 4–5 and 10–15 disconnected. Both buses detect and clear overload, LinkDown alone blocks ARM, and `cli task-stats` confirms required stack headroom. Use the [aux bare-board procedure](../docs/bench.md#auxiliary-controller-phase-7). |
| `ota_smoke --baseline <baseline> --candidate <candidate>` | User approval, matching baseline and distinct candidate images, and the F9 partition table. Confirmation, rollback, NVS preservation and original firmware restoration pass. Use the [OTA procedure](../host/README.md#ota-f9). |

## Phase A3 automated criteria

| ID | Criterion | Automated by |
|---|---|---|
| HIL-AFFINITY | Unloaded loop placement, persistence and restoration | `test_loop_affinity.py::test_loop_affinity` |
| HIL-STACK-NORMAL | Link stack marks on normal firmware during loop placement | `test_loop_affinity.py::test_loop_affinity_link` |
| HIL-STACK-BENCH | Link stack marks and effective affinity on bench firmware | `test_loop_affinity.py::test_loop_affinity_bench` |
| HIL-MOTOR-FUNCTION | Unloaded PWM and encoder firmware behavior | `test_motor.py::test_motor_real_no_motor` |
| HIL-MOTOR-POOL | Unloaded actuator and encoder pool exhaustion | `test_motor.py::test_motor_pool` |
| S5-1-FUNCTION | Unloaded servo firmware behavior | `test_servo.py::test_servo_real_no_servo` |
| S5-1-POOL | Unloaded servo channel and timer pool exhaustion | `test_servo.py::test_servo_pool` |
| HIL-AUX-BARE | Bare aux bus overload and ARM interlock | `test_aux.py::test_aux_bus_bench` |
| HIL-CORE-SMOKE | Device discovery, benign diagnostics and normal-image bench refusal | `test_core.py::test_hardware_smoke` |
| HIL-PROTOCOL | Production UART framing and protocol reply contracts | `test_core.py::test_smoke_protocol_firmware` |
| HIL-CORE-LAYOUT | Mock layout, reboot persistence and cleanup | `test_core.py::test_smoke_core_firmware` |
| HIL-SAFE-MODE | Bench safe-mode entry and persisted layout recovery | `test_core.py::test_smoke_core_safe_mode` |
| HIL-SAFETY | Mock arm, mailbox, watchdog and disarm behaviors | `test_core.py::test_smoke_safety_firmware` |
| HIL-SAFETY-BENCH | Bench crash behavior and recovery with mock outputs | `test_core.py::test_smoke_safety_bench` |
| HIL-WATCHDOG | Bench watchdog panic and reboot recovery | `test_core.py::test_smoke_safety_wdt` |
| HIL-SOURCES | Source references and binding validation with mock modules | `test_core.py::test_smoke_sources_firmware` |
| HIL-CAPTURE-MOCK | Mock capture trigger and readback | `test_capture.py::test_capture_mock` |
| HIL-TESTGEN-MOCK | Mock test generator command and signal behavior | `test_testgen.py::test_testgen_mock` |
| HIL-CLOCK | Device clock fit and held-out timing residual | `test_time.py::test_time_sync` |
| HIL-IDENTITY | Device identity and saved name restore | `test_identity.py::test_identity` |
| HIL-LINK-RATE | UART baud trial and restoration on the existing pins | `test_link.py::test_link_rate_trial` |
| HIL-MOTOR-MOCK | Mock motor control, watchdog and layout round trip | `test_motor.py::test_motor_mock` |
| HIL-MOTOR-STALL | Bench mock-motor stall and watchdog recovery | `test_motor.py::test_motor_mock_stall` |
| HIL-IMU-MOCK | Mock IMU signals and settings | `test_imu.py::test_imu_mock` |
| HIL-OTA | Explicit production OTA baseline, rollback and restoration | `test_ota.py::test_ota_bench` |
| HIL-IMU-MISSING | Missing-sensor behavior on unloaded I2C | `test_imu.py::test_imu_missing_sensor` |
| HIL-UART-APP | All 22 standalone UART HIL app cases | `test_uart_comm.py` |
| HIL-CONFORMANCE | Pinless descriptor-driven conformance across non-GPIO hostable module types | `test_conformance.py::test_conformance_pinless` |
| HIL-CONFORMANCE-GPIO | Unconnected-pin descriptor-driven conformance across local GPIO module types | `test_conformance.py::test_conformance_gpio` |

**A3 gate passed during B1.** On 8–9 December 2026 IST, COM3 and COM4
enumerated on the verified unloaded board, and the user approved the GPIO
campaign. Runs `20261208-181011-81c041f` and `20261208-182853-81c041f`
each passed 27 cases in the first attempt. Only the explicit-image OTA
case deferred. The COM4 minima from both runs seed the normal and bench
references. Raising the normal `diag` reference by 1,024 B tripped the
256 B regression check in `20261208-184449-81c041f`. The standalone UART
HIL app passed all 22 cases in `20261208-184727-81c041f`. Each run verified
normal firmware, the saved layout, disarm, and bench-command refusal. See
the [hardware log](hardware-log.md).

**B1 scheduled qualification pending.** The installed Windows service verified
the busy skip with the shared lock held. The live dispatch passed 49 tests and
verified normal restoration, the private artifact, and the public PR comment.
Before closing B1, log three consecutive qualifying 04:17 IST scheduled runs.
Each needs the required tests, including all 22 UART HIL cases, valid evidence,
COM4 stack captures and verified normal restoration. Named GPIO pool and
explicit OTA image deferrals are allowed. See the [B1 gate](hil_automation/phase-b1.md#gate).

**A4 gate passed.** On 2026-12-08, after the #208 review fixes,
`python tools/hil.py run --suite bare --only test_conformance` passed on COM3
from a clean tree (`1cdbd446ff38`, `normal` image `0.3.2+g04187c9`, run
`20261208-112614-04187c9`, `dirty: false`, verified by `hil.py review`) with
zero reruns against an unloaded board (`unconnected = [39, 40, 41, 42, 47]`):
- `HIL-CONFORMANCE` verified all 5 non-excluded pinless types:
  `controller.cascade_pid`, `actuator.mock`, `feedback.mock`, `imu.mock` and
  `fusion.mock`.
- `HIL-CONFORMANCE-GPIO` verified all 5 local GPIO types:
  `actuator.pwm_dir`, `feedback.quadrature`, `actuator.servo_pwm`, `bus.spi`
  and `bus.i2c`. None was short of pins.
- `check_accounting()` held: 6 peer/sensor types in `BENCH_EXCLUSIONS`, and
  `bus.sim` the only unregistered type, as `EXPECTED_UNREGISTERED` lists.
- Every action outcome matched `ACTION_POLICY`.
- `hil.py` verified the normal image, the saved 1000/100 Hz loops-only
  layout, the disarmed state and the `bench-crash` refusal after cleanup.

The earlier run `20261208-100353-c2fb205` passed the same cases but ran a
dirty tree. Both are in the [hardware log](hardware-log.md).

The physical gate also settles these review questions (2026-12-08), each only
checkable on the board:

- The guarded flash's esptool session: settled on 2026-12-08 during
  `hil.py recover 20261208-095728-c2fb205` after fixing `SlotFlash.program` in
  `tools/bench_fw.py` to set `loader.sync_stub_detected = True` on the already
  running `esptool` stub; `recovery-flash.log` verified stub reuse (`Stub is
  already running. No upload is necessary.`), the `460800` baud change, flash
  verification, the RTS hard reset, and port close before normal verification.
- An interrupted app write followed by a reset: whether the bootloader falls
  back to the other slot, and that `hil.py recover` then refuses and the manual
  procedure in [bench.md](../docs/bench.md#hil-runner-and-recovery) restores the board.
- The UART HIL app on COM3 passed its readiness check and all 22 tests on
  the first attempt during B1 (`20261208-184727-81c041f`).
- `smoke_safety_firmware.py --bench --wdt` finished inside the harness's
  120 s timeout during both B1 qualification passes.
- An interrupt during a layout-changing test: whether the 20 s grace before the
  hard kill lets the layout restore finish, or the runner's layout repair does.

## Motor, encoder and scope

Use one wiring setup for the base motor tests, sweep, capture and GUI checks. The CLI smoke scripts restore their temporary layouts. For the GUI checks, stage the equivalent real actuator, encoder and controller layout once and select the mode each check requires.

### Default motor smoke and deliberate stall (F5a-1 / F5a-2 / F5b)

- **Run.** `python host/test/motor_smoke.py --cli <cli> --endpoint serial://COM3 --modules real --confirm-first-run --pwm-pin P --dir-pin D --enc-a A --enc-b B --cpr C [--gear G] [--duty-cap 0.2] [gains/targets/tolerances]`, normal firmware (25 kHz PWM, 1000 ns filter). Run that baseline once, then the same with `--stall` on a `CONFIG_CORE_BENCH_CRASH=y` build (flash the normal firmware afterwards). Both passed on the bare board with `--no-motor` (`--pool-check` on the normal build)
- **Needs.** Motor driver, motor and encoder
- **Verify.** Follow the first-run procedure. Check encoder polarity in open loop before entering closed loop, then verify velocity and position tracking, watchdog force and longest tick. The `--stall` run stalls the control loop for 2 s in velocity mode.
- **Pass.** Polarity is positive, tracking is within the specified tolerances and the normal run has zero overruns. The watchdog trip sets `forced` and zero applied duty, and the encoder moves at most 2 counts in 0.5 s. The stall raises Fault/LoopStalled and the encoder moves at most 25% of its free run at the pre-stall speed. After the stall, `forced` is set and duty is zero. The stall counts toward overruns.

### PWM and encoder filter sweep (Runtime settings 3)

- **Run.** Use the default motor smoke command above with `--pwm-freq F --glitch-ns N` on normal firmware. Cover F 5000, 20000 and 100000 Hz within the driver's rating, and N 0, 1000 and 10000 ns. Each sweep run covers the F5 motor-path criteria at those settings. Then, with the motor supply off and a scope on PWM and DIR, use the same real pin arguments with `--loop-rate 2000 --pwm-freq 5000 --no-motor` for reversal, and separately with `--no-motor --freq-check`. These workflows passed on the bare board using the chip's own frequency counter.
- **Needs.** Motor driver, motor, encoder and scope.
- **Verify.** Follow the first-run procedure and use each sweep run for F5 motor-path coverage at those settings. Measure PWM frequency and duty at the pin, and observe DIR against the PWM pulses on a reversal.
- **Pass.** Tracking and stop meet the default motor smoke criteria at every tested frequency and at filter settings 0 and 1000 ns. At 10000 ns the encoder loses no counts while edges stay over 10 µs apart. Measured frequency is within 1% of the requested value and DIR never changes during a PWM pulse on a reversal.

### Test generator and capture (F7b)

- **Run.** `python host/test/testgen_smoke.py --cli <cli> --endpoint serial://COM3 --modules real --confirm-first-run --pwm-pin P --dir-pin D --enc-a A --enc-b B --cpr C [--gear G --duty-cap 0.2 --probe-duty 0.1 --min-response R] --loop-rate 1000` (normal firmware). Same workflow passed with mocks on vdev and bare board
- **Needs.** Motor driver, motor and encoder
- **Verify.** Follow the first-run procedure. Check for a positive step before the chirp, capture the generated input and response at 1 kHz, and verify STOP, hold, fresh-command handoff and watchdog cancellation.
- **Pass.** The positive response exceeds the supplied minimum. The step and chirp stay bounded, with regular capture and zero overruns. A fresh command takes over after STOP. The original layout and settings are restored.

### GUI manual commands (H2d-2)

- **Run.** In PowerShell, substitute the binary path and hardware-specific values. Use normal firmware with controller `32:0` in `open_loop`. Set the minimum response `R` for the motor. The dry run passed on vdev with a mock actuator (`112:0:512` input, `112:0:256` response, minimum 0.5).

   ```powershell
   $env:DRIVELINK_GUI_BENCH_ENDPOINT = 'serial://COM3'
   $env:DRIVELINK_GUI_BENCH_INPUT = '32:0:514'
   $env:DRIVELINK_GUI_BENCH_VALUE = '0.1'
   $env:DRIVELINK_GUI_BENCH_RESPONSE = '32:0:257'
   $env:DRIVELINK_GUI_BENCH_MIN_RESPONSE = 'R'
   & '<path to gui_monitor_tests.exe>' benchCommand
   ```

- **Needs.** Motor driver, motor and encoder
- **Verify.** Follow the first-run procedure. Send `duty_sp` through the GUI value group and read it back over a Monitor subscription. Exercise the ramp to zero on release, Latch past the watchdog, Hold all and DISARM. In the GUI, manually drag and release, use Latch and press Esc while dragging.
- **Pass.** Readback equals the sent value and velocity magnitude reaches at least R while commanded. The input is zero after release and after Hold all. The device stays armed after 0.5 s latched and is disarmed at the end. In manual checks, release ramps to rest and Esc stops the motor immediately.

### GUI Tune and auto re-run (H2e-1 / H2e-2)

- **Run.** In PowerShell, substitute the binary path and hardware-specific values. Use normal firmware with controller `32:0` in `velocity` with working gains. Set the step `S` and minimum response `R` for the motor. Dry runs passed on vdev, including the gain-change path, and on the bare board with `DRIVELINK_GUI_BENCH_STAGE_MOCK=1` for H2e-1.

   ```powershell
   $env:DRIVELINK_GUI_BENCH_ENDPOINT = 'serial://COM3'
   $env:DRIVELINK_GUI_BENCH_TUNE = '32:0'
   $env:DRIVELINK_GUI_BENCH_TARGET = '32:0:512'
   $env:DRIVELINK_GUI_BENCH_RESPONSE = '32:0:257'
   $env:DRIVELINK_GUI_BENCH_STEP = 'S'
   $env:DRIVELINK_GUI_BENCH_MIN_RESPONSE = 'R'
   $env:DRIVELINK_GUI_BENCH_GAIN = '32:0:32'
   & '<path to gui_tune_tests.exe>' benchTune
   ```

- **Needs.** Motor driver, motor and encoder
- **Verify.** Follow the first-run procedure. Run a Tune step on `velocity_sp` through capture configuration, arm, START, TestgenDone and readback. Check metrics, return to zero and Stop mid-run. For H2e-2, raise `vel.kp` by 10% to trigger an auto re-run, then return it to its original value during a 3 s run to cancel and re-run. Stop and disarm. In the GUI, manually try a gain drag between runs, F5, Stop, Esc mid-run, a slider drag mid-run with Auto re-run enabled, A/B and Restore.
- **Pass.** A completed run has post-trigger samples, regular timing, response magnitude of at least R and a rise-time metric. `velocity_sp` reads zero after each run and after cancellation. Stop gives a stopped run. Auto re-run completes with the new gain, the canceled run is discarded, and `vel.kp` returns to its original value. The device finishes disarmed. In manual checks, Esc stops the motor immediately and marks the run with DISARM, while a gain drag stops the motor before the re-run.

### GUI plant identification (H2e-3)

- **Run.** In PowerShell, substitute the binary path and hardware-specific values. Use normal firmware with controller `32:0` in `velocity` with working gains. The test commands `duty_sp` during the step. Set the minimum gain `K` for the motor. Optional settings are `DRIVELINK_GUI_BENCH_FROM`, `DRIVELINK_GUI_BENCH_DURATION` and `DRIVELINK_GUI_BENCH_APPLY=0`. A dry run passed on vdev.

   ```powershell
   $env:DRIVELINK_GUI_BENCH_ENDPOINT = 'serial://COM3'
   $env:DRIVELINK_GUI_BENCH_IDENTIFY = '32:0'
   $env:DRIVELINK_GUI_BENCH_TO = '0.2'
   $env:DRIVELINK_GUI_BENCH_MIN_GAIN = 'K'
   & '<path to gui_tune_tests.exe>' benchIdentify
   ```

- **Needs.** Motor driver, motor and encoder
- **Verify.** Follow the first-run procedure. Exercise the GUI's plant identification path, including the switch to `open_loop`, mode restoration, the return to zero and the FOPDT velocity fit. Apply the suggested gains and restore the originals. Stop another run mid-step and disarm. Manually check the tab, confirmation, Esc during a step and the speed choice.
- **Pass.** The mode reads `velocity` after each step and after Stop, and `duty_sp` reads zero. The gain K is positive and meets the specified minimum. The fit is usable, T and L are plausible for the motor, and timing is regular. The device finishes disarmed. In the manual check, Esc stops the motor immediately and restores the previous mode.

## BNO055 and GUI calibration

Use the same physical BNO055 setup. The last logged run used SDA 41, SCL 42 and address 0x28. Keep the sensor connected and reuse its calibration if it still reports all four levels at 3. The firmware check restores its temporary layout, so verify the real IMU instance and calibrated samples before starting the GUI check.

### Firmware calibration and persistence (F6)

- **Run.** `python host/test/imu_smoke.py --cli <cli> --endpoint serial://COM3 --modules real --sda 41 --scl 42 --address 0x28 --calibration-wait 300` on normal firmware. Add `--stack-wait 45` for stack observation. The mock and `--missing-sensor` workflows passed on the bare board. On 2026-11-26 the real sensor passed with `--skip-calibration`. The full calibration attempt stayed at 0/3/3/3, as it did in a separate sensor app. Full calibration and exact profile readback from the calibrated sensor remain open. [Previous runs](hardware-log.md)
- **Needs.** BNO055, suitable I2C wiring/pull-ups
- **Verify.** Check the signal groups with the sensor stationary. Reach 3/3/3/3, apply the profile and test boot restore in CONFIG. Verify recovery to NDOF and restoration of the layout and settings.
- **Pass.** Fresh samples have plausible quaternion, gravity and temperature values. All four levels reach 3 before capture. The CONFIG profile reads back exactly and all staged parameters survive SAVE and reboot. Mode changes and cleanup pass, and every task retains more than 1 KB of stack space. Check physical orientation and calibration quality on the sensor.

### BNO055 measurement scaling (#136)

- **Status.** Pending a physical BNO055. The 2026-12-04 read-only check found the documented loops-only board on COM3, on the prior firmware.
- **Run.** Use normal firmware with the measurement scale parameters and a real BNO055 in NDOF. With the device disarmed and the sensor stationary, record a fresh `gravity.z` sample with the Z axis vertical and set `calibration.gravity_scale_z` to 2. Check fresh samples, SAVE, reboot, and check again. Change the divisor in RAM and REVERT. Restore the original divisors, subscription group and layout afterward.
- **Pass.** `gravity.z` is half the baseline within stationary sensor variation, including after SAVE/reboot and again after REVERT. X/Y gravity and the fused orientation still track the same stationary pose. On riggu, compare repeated marked turns with gyro Z at unity and with the measured divisor. The scaled integral should agree with the physical turn within repeatability before switching the EKF back to `/imu`.

### GUI calibration and orientation (H2f)

- **Run.** In PowerShell, substitute the binary path and hardware-specific values. Use normal firmware and the real `imu.bno055` on the sensor loop in NDOF with no unsaved changes. Substitute its ref if different from `48:0`. The dry run passed on vdev with a calibrated `imu.mock` (`_IMU=114:0`, `_CAL_WAIT=30`).

   ```powershell
   $env:DRIVELINK_GUI_BENCH_ENDPOINT = 'serial://COM3'
   $env:DRIVELINK_GUI_BENCH_IMU = '48:0'
   $env:DRIVELINK_GUI_BENCH_CAL_WAIT = '300'
   & '<path to gui_panel_tests.exe>' benchCalibration
   ```

- **Needs.** BNO055, suitable I2C wiring/pull-ups
- **Verify.** Calibrate as needed while the script prints levels every 5 s. In the panel, Read at 3/3/3/3, Export and Import that file, and Apply (write, then apply). Check the new sample and staged `calibration.*` parameters, then REVERT. During calibration motions, manually check the levels, orientation preview against the physical axes and heading convention. Also try a file from another device, Cancel when applying, and Esc during Apply.
- **Pass.** Read, Export and Apply succeed at 3/3/3/3. Re-importing the exported file shows no warnings. The panel reports "Applied" with fresh samples, staged parameters match the file, levels stay at 3 and cleanup leaves no unsaved changes. In manual checks, preview axes turn with the sensor, yaw increases clockwise, the other-device warning appears and Cancel sends nothing.

## Pi UART, agent and published packages

Use the same Pi 5 and ESP wiring for the UART checks. Connect 3.3 V TX and RX crossed to ESP RX 44 and TX 43 with a common ground. Disconnect the CH343 TX drive and disable the Pi serial console.

1. Run the local-package install and reboot checks, then use that service for Windows discovery.
2. Stop the agent for direct timing and direct CLI baud checks. Start it with automatic baud for the agent path. Restore 921600 on GPIO43/44 before moving on.
3. Run the local-package removal and purge phase after the dependent UART and discovery checks. Start the published apt install on the resulting clean package state and use the apt-installed agent for the ROS checks. Preserve that apt install across releases for the upgrade phase.

### Local package deployment and reboot (H3c)

- **Run.** On the Pi 5 with Ubuntu 26.04 arm64, run `sudo python3 host/test/deploy_check.py --debs <dir with arm64 drivelink-cli and drivelink-agent .debs> --phase install --endpoint serial:///dev/ttyAMA0 --bind 0.0.0.0` (or `--endpoint auto` if it selects GPIO UART). Run `sudo reboot`, then repeat the deployment command with `--phase after-reboot`. Use the printed token and device `check` for [Windows discovery](#windows-discovery-h3b-2). Use the installed CLI with the agent stopped for [clock stability](#clock-stability-on-gpio-uart-f8). Repeat the deployment command with `--phase remove` after the dependent checks. Dry runs passed on WSL with vdev and the CH343.
- **Needs.** The Pi 5 with Ubuntu 26.04, the ESP on its GPIO UART, a PC on the same LAN
- **Verify.** The arm64 packages, the service as `drivelink` under its hardening on a real UART, `--list-ports` naming the UART, an upgrade that leaves the MainPID alone, the service after a reboot, a LAN bind found by the GUI
- **Pass.** Every phase prints PASS. The enabled service initially has no devices. The configured device comes online through the agent, and `info` and `status` succeed with the device disarmed. The upgrade leaves MainPID unchanged. The enabled service and device are online after reboot. Remove keeps `/etc/drivelink`. Purge deletes it and the service user. The discovery and clock results below also cover those parts of H3c.

### Windows discovery (H3b-2)

- **Run.** In PowerShell, substitute the binary path and hardware-specific values. Advertise the LAN-bound Pi agent as `robot-pi` and use the deployment check's token and device. Also run `drivelink-cli agent-browse` and check the Agent tab by hand. Mirrored WSL found the agent from WSL, while `benchDiscovery` on the same PC ended in "not found" as expected. [Discovery bench notes](../docs/bench.md#finding-the-agent-mdns)

   ```powershell
   $env:DRIVELINK_GUI_BENCH_DISCOVER = 'robot-pi'
   $env:DRIVELINK_GUI_BENCH_TOKEN = '<token>'
   $env:DRIVELINK_GUI_BENCH_DEVICE = '<alias>'
   & '<path to gui_remote_tests.exe>' benchDiscovery
   ```

- **Needs.** Pi with the agent installed and Windows PC on the same LAN.
- **Verify.** The Windows GUI discovers the agent's instance, address and version, lists its devices with the token and connects as an observer. Check that `systemctl stop` sends the goodbye that removes the agent. Turning discovery off in Settings stops browsing.
- **Pass.** The GUI finds the agent within 10 s with protocol 3. The device list answers and the GUI connects with no command groups. The agent disappears within two rounds of stopping.

### Clock stability on GPIO UART (F8)

- **Run.** `python host/test/time_smoke.py --cli ./drivelink-cli --endpoint serial:///dev/serial0 --duration 180 --jitter-us 100 --report time-pi-idle.json`, then repeat with `--traffic --report time-pi-traffic.json`. Shared workflow passed on TCP/PTY and bare-board CH343
- **Needs.** Pi GPIO UART at 921600 with the serial console disabled. Use the 3.3 V wiring and CH343 disconnect procedure above.
- **Verify.** Measure idle and loaded clock stability from production I/O timestamps. The metric is the p95 held-out low-RTT midpoint residual.
- **Pass.** Both user-operated runs achieve at least 95% successful pings, a mature drift fit, a residual of at most 100 µs and a prediction change of at most 2 ms. Restore the original settings.

### Baud trials on GPIO UART (Runtime settings 5b (Pi UART))

- **Run.** On the Pi 5 over `/dev/ttyAMA0` (or `/dev/serial0`), with normal v12 firmware and `drivelink-agent` using `"baud": "auto"`: test every baud rate the Pi UART supports through `drivelink-cli` (`set 0:0:48=<rate>`, `save`, `reboot`, `link-confirm`), through `drivelink-agent` (auto-confirm on reconnect), and an unconfirmed trial reverting after 30 s. Restore 921600 on GPIO43/44. Dry run passed on CH343 (Windows and WSL) and Linux PTY vdev
- **Needs.** Pi 5 GPIO UART wired to ESP32-S3 (3.3 V TX/RX crossed to GPIO 44/43, common GND)
- **Verify.** Auto-baud detection on `/dev/ttyAMA0`, baud trials and confirmation through CLI and `drivelink-agent`, unconfirmed revert
- **Pass.** Every supported rate confirms and survives reset. An unconfirmed trial reverts to 921600 within 30 s. The agent keeps the detected rate, and the link returns to 921600 on GPIO43/44 at the end.

### Published apt install and upgrade (H3d)

- **Run.** On the Pi 5 (Ubuntu 26.04 arm64) with DriveLink packages absent, run `sudo python3 host/test/apt_repo_smoke.py --url https://drivelinkorg.github.io/drivelink_v2 --phase install`. Keep that installation and, once a newer release is published, repeat with `--phase upgrade`. The install dry run passed on WSL against a locally signed repository. The upgrade phase needs two published versions. H3c tested the service-PID invariant during a local package upgrade.
- **Needs.** Pi 5 with internet access. The upgrade needs a second published release.
- **Verify.** Check the HTTPS key download and printed fingerprint, the deb822 source for the Pi's codename, and `apt install` of the release's arm64 agent and CLI. Check service state after installation and continuity during `apt upgrade`.
- **Pass.** Every install step prints PASS. The fingerprint matches `packaging/apt/FINGERPRINT` and `systemctl is-active drivelink-agent` reports active. During upgrade, both versions increase, MainPID is unchanged and the restart notice prints.

## Physical UART pin change

Use one external jumper-wired UART adapter setup for all three client paths. Restore the original link between paths. Use the [link recovery procedure](../docs/bench.md#link-trial) if needed.

### UART pin trial via CLI, direct GUI and agent (Runtime settings 5b (real pin change))

- **Run.** Move UART wires during the 120 s pin trial: stage `link.tx_pin` / `link.rx_pin` (e.g., 17/18) via `drivelink-cli` (`set 0:0:49=17 0:0:50=18`, `save`, `reboot`, move wires, `link-confirm`) and through the GUI Device settings card (direct and through `drivelink-agent`), then restore to TX 43 / RX 44 the same way. Dry run passed on Linux PTY vdev (`wires 17 18` scenario) and bad-pin revert passed on bare board
- **Needs.** External USB-UART adapter with jumper wires (disconnect CH343 TX drive, or a board exposing alternate UART headers)
- **Verify.** Move TX/RX to the new GPIOs within the 120 s trial window. Check auto-detection and confirmation on the new pins, persistence after a power cycle and restoration to GPIO43/44.
- **Pass.** `link-confirm` / GUI reports `Confirmed`, `get 0:0:49 0:0:50` reads 17/18 after a reset, then restores cleanly to 921600 on 43/44

## ROS robot on stands and floor

Use the same Pi and installed agent. Start with read-only state on stands, then controlled motion on stands, then floor bring-up. Include a calibrated IMU in these runs to cover orientation and yaw.

### Read-only state on stands (H4a)

- **Run.** On the Pi 5 with the packaged agent and the real ESP (robot on stands with wheels free) for a read-only check. Build the [ROS workspace](../host/ros/drivelink_bringup/README.md) with `colcon build --packages-up-to drivelink_hardware` and source it, then `python3 host/test/ros_state_check.py --device <alias> --token-file /etc/drivelink/token --joint left_wheel=<left label> --joint right_wheel=<right label> --imu imu=<imu label> --state-rate 100 --report ros-state-check.json` (the ROS user in the `drivelink` group). Dry run passed on Jazzy in Docker (2026-11-21): `--mock` against vdev behind the agent, checks 1, 2 and 5 PASS, 3 and 4 SKIPPED
- **Needs.** The Pi with ROS Lyrical, the agent installed, the robot on stands
- **Verify.** Run `ros2_control_node` with the plugin, `joint_state_broadcaster` and `imu_sensor_broadcaster`. Check `/joint_states` and IMU data at the state rate, with the IMU at rest, after turning each wheel one revolution forward by hand, and when tilting the robot nose up.
- **Pass.** Exit 0 with finite values, streams at least 80% of the state rate and quaternion magnitude within 0.02 of 1. At rest, acceleration magnitude is 9.81 ± 0.5 m/s² and angular rate magnitude is below 0.05 rad/s. Each wheel reports +2π ± 15% and below 0.05 rad/s when still. A negative turn reading indicates inverted polarity. Pitch changes 20–40° with the REP 103 sign and the component remains active.

### Command and lease checks on stands (H4b)

- **Run.** On the Pi 5 with the packaged agent and the real ESP with the robot on stands and the wheels off the ground. Follow the first-run procedure and use a controller `duty_limit` of at most 0.2 or `--set-duty-limit`. Source ROS and the workspace, then run `python3 host/test/ros_command_check.py --device <alias> --token-file /etc/drivelink/token --joint left_wheel=<left label> --joint right_wheel=<right label> --confirm-first-run --report ros-command-check.json` as a ROS user in the `drivelink` group. When DDS on a single machine delivers nothing, use `FASTDDS_BUILTIN_TRANSPORTS=SHM`. Dry run passed on Lyrical in WSL (2026-11-21): `--mock` against vdev behind the agent, all 33 results PASS
- **Needs.** The Pi with ROS Lyrical, the agent installed, the robot on stands, motors and encoders wired
- **Verify.** The command path through `ros2_control_node` and `forward_command_controller` per wheel: velocity, position and duty (mode written, ARM on claim, DISARM on release), polarity, a NaN hold, a velocity → position switch while armed (5b), a GUI Take ending the component, the device disarmed on every exit
- **Pass.** Exit 0 with positive velocity within 30% of +2 rad/s, then back under 0.2 rad/s. A +1 rad step reaches within 0.15 rad in 3 s, and duty +0.15 produces positive velocity. The device stays armed and still with no command. After the Take, the component leaves active state within 1 s and the device disarms. Cleanup reads disarmed.

### Robot bring-up from the published packages (H4c / H4d)

- **Install.** Use a release with the arm64 Lyrical packages and follow the [ROS apt setup](https://drivelinkorg.github.io/drivelink_v2/ros/install/). Install `ros-lyrical-ros-base ros-lyrical-drivelink-bringup` with apt. Source `/opt/ros/lyrical/setup.bash` in a fresh terminal. Verify that all four DriveLink ROS packages are at the release's arm64 version and that `ros2 pkg prefix drivelink_bringup` prints `/opt/ros/lyrical`.
- **Run.** `python3 host/test/ros_bringup_check.py --device <alias> --token-file /etc/drivelink/token --left-label <left label> --right-label <right label> --imu-label <imu label> --controllers-file <robot YAML> --report ros-bringup-check.json` from an interactive terminal. The ROS user must be in the `drivelink` group
- **Needs.** Pi, ESP, drive motors and encoders, calibrated IMU, GUI client, clear floor and stands
- **Verify.** Confirm wheels off the floor, current-limited supply, duty cap and power switch. Check forward polarity, then floor travel, IMU yaw, a deliberate DISARM that raises component ERROR, explicit recovery and a GUI Take
- **Pass.** Exit 0. Positive wheel travel, floor odometry within 20% or 3 cm of measured travel, positive IMU yaw after a positive turn, recovery restores drive with a fresh command, and status confirms disarmed after shutdown
- **Record.** One run in the apt environment can supply both H4c's physical bring-up evidence and H4d's packaged launch evidence. For a source-built run, source the workspace and use the same command. Keep H4d open until the apt-installed launch passes. The packaged launch check passed on vdev in both amd64 ROS containers.

## Servo (LEDC PWM)

Use a bare ESP32-S3 board for `S5-1` and `S5-2` (ask before driving output pins; `servo_smoke.py` restores its temporary layout). For `S5-3`, power the servo from an external 5 V current-limited supply sharing GND with the ESP32-S3, keep the horn unobstructed, and verify safe pulse bounds before arming.

### Servo bare-board & pool check (S5-1)

- **Run.** `python host/test/servo_smoke.py --cli <cli> --endpoint serial://COM3 --modules real --no-servo --pwm-pin P --pool-check --stack-wait 45` on normal firmware with `COM4` console logging (`diag.stack_log_s`). On 2026-11-29 the full functional and 8-channel / 4-timer pool workflow passed on the bare board over `COM3` at 1000 Hz (longest tick 230 µs, 0 overruns, layout restored), while `COM4` was absent; only the `COM4` task stack high-water mark observation remains open. [Previous runs](hardware-log.md)
- **Needs.** Bare ESP32-S3 board with `COM3` (protocol) and `COM4` (native USB console for stack marks; no servo required)
- **Verify.** Add/configure/save/reload, unset-pin `InitFailed` stage 1 & ARM refusal (`StartFailed`), 8-channel / 4-timer LEDC pool exhaustion (`InitFailed` stage 2), `ConfigInvalid`, `stop_pwm` / `hold_park`, `release` / `park` actions, `testgen` handoff, watchdog disarm, zero overruns, task stack high-water marks > 1 KB on `COM4`, layout restored.
- **Pass.** All smoke assertions pass, zero loop overruns, longest tick within budget, all task stack marks > 1 KB.

### Servo PWM frequency & pulse-width scope check (S5-2)

- **Run.** `python host/test/servo_smoke.py --cli <cli> --endpoint serial://COM3 --modules real --no-servo --pwm-pin P --pwm-freq F` at `F = 50, 100, 333` Hz with an oscilloscope or logic analyzer on pin `P` (normal firmware).
- **Needs.** Bare ESP32-S3 board + oscilloscope or logic analyzer
- **Verify.** Measure frequency accuracy, pulse width at `min_angle`, `0`, `max_angle`, `trim`, `invert`, clean low idle level in `stop_pwm` / after `release` / on `DriverFault` / on `ConfigInvalid`, and clean resumption of pulses on the next command after `ledc_stop`.
- **Pass.** Measured frequency within 1% of target, pulse widths within ±3 µs of `applied_pulse_us` (14-bit quantization + clock tolerance), idle output stays cleanly low (0 V) with zero glitches on disarm/release/resume.

### Physical servo bring-up, slew & failsafe (S5-3)

- **Run.** `python host/test/servo_smoke.py --cli <cli> --endpoint serial://COM3 --modules real --confirm-first-run --pwm-pin P --min-us 1000 --max-us 2000` (with servo on an external 5 V current-limited supply sharing GND with ESP32-S3, horn unobstructed).
- **Needs.** RC PWM servo + external 5 V current-limited supply
- **Verify.** Confirm horn stays limp before ARM and on ARM before the first command; moves smoothly to center, limits, and under `max_speed` slew; `release` de-energizes the horn; `park` moves to `park_position`; watchdog timeout stops pulses in `stop_pwm` and holds `park_position` in `hold_park`.
- **Pass.** Smooth, glitch-free mechanical motion matching polarity and limits; safe failsafe behavior verified in both `stop_pwm` and `hold_park`.

## Aux bus bring-up (Phase 5c and 7)

### SPI and I2C bare-board smoke (Phase 5c)

- **Status.** Passed on 2026-12-06 with the bus pins isolated and DriveLink
  on normal firmware. On the COM4 repeat, the main and both loop stacks
  had at least 2,180 bytes free in each layout. The saved layout and loop
  rates were restored. See the [hardware log](hardware-log.md).
- **Run.** On normal Phase 5c firmware, after approval for SPI GPIO10–13,
  I2C GPIO4–5 and BOOT0 GPIO14–15, use
  `python host/test/aux_bus_bench.py --cli <cli> --endpoint serial://COM3 --confirm-bare-board --report <path>`.
  Use a bare board with a clean saved loops-only layout and idle groups.
  Collect stack high-water marks for main and both loops via the native USB
  console when available. Each transport starts from the original layout.
  If a failure leaves a recovery record, keep the pins disconnected,
  recover protocol access with NVS preserved, and run the printed
  `--restore <record>` command on that board.
- **Pass.** On each bus, the master, node and its aux servo start
  after SAVE/reboot. `LinkDown` is the sole active ARM blocker with the
  aux absent. `BusOverloaded` raises at 2 kHz and clears after a second
  of consecutive in-budget ticks at the baseline rate, and
  `BusFault` stays clear with the bus idle. The original saved layout and
  rates are restored, disarmed. Record loop timings and stack marks above
  1 KiB free.

### Two-devkit HIL (Phase 7)

- **Status.** The two-devkit gate passed on 2026-12-06. SPI ran
  10,350 clean exchanges at 10 MHz and 1 kHz. I2C ran 10,004 clean
  exchanges at 100 kHz and 50 Hz. The 400 kHz jumper-only trial lost
  1,627 of 10,268 exchanges. See the [hardware log](hardware-log.md)
  for the protocol, output pad and unloaded ROS results.
- **Run.** Use the [bench procedure](../docs/bench.md#auxiliary-controller-phase-7)
  and retain the device reports, COM5 console logs and digital pad evidence.
  Restore the original layout and settings after each case.

| Check | Status | Pass evidence |
|---|---|---|
| Steady cyclic | Passed on both bare-board profiles. | Run at least 10,000 clean exchanges with zero unexpected losses and loop overruns. SPI node 0 uses 10 MHz / 1 kHz. I2C uses matching master and aux clock settings at 100 kHz / 50 Hz. Record aux service time and more than 1 KiB free on both aux stacks. |
| Reset and CONFIGURE refusal | Passed on both buses | Disarmed reset recovers cyclic with different session IDs. Reserved pin refusal reports the rejected channel and reason and blocks ARM. Device-side ticks stay in budget against the matching HELLO baseline, with at most one record per code per second. |
| Armed link loss, request interruption and watchdog | Protocol passed on both buses. The I2C armed aux-reset case passed at 100 kHz / 50 Hz. | Fault disarms DriveLink, LinkLost clears, fault acknowledgement succeeds, and LinkDown blocks ARM while the link is down. Verify the aux watchdog latch and record its reported automatic timeout. |
| Unloaded output pins | SPI and matched-rate I2C servo pad checks passed. SPI motor-pad watchdog check passed. | Observe commanded pulses, servo stop and park after DISARM and watchdog, and SPI PWM and enable held low until explicit re-arm and a fresh command. |
| I2C held SDA, held SCL and missing response | Protocol passed | Held lines report clear attempts; reopening after release returns to cyclic. The aux-in-reset test reports aborts and resumes without a bus clear or reopen. |
| I2C straps and absent peer | Passed with both straps at 100 kHz / 50 Hz. | Repeat the single-aux baseline on the matched jumper-only profile at each strap. Require absent-address aborts, zero healthy-node losses in the window, zero reopens and a return to steady cyclic traffic. |
| WSL agent and unloaded ROS | Agent passed on both buses. Unloaded SPI ROS passed. | Discovery and link state agree with the direct session. With all actuator pins unloaded, publish finite stationary joint state from the aux-backed cascade joint, exercise controller activation and a zero velocity command, and verify disarm on teardown. Return COM3 to Windows. |

### Three-microcontroller digital fixture (Phase 12)

Use the two S3 endpoints and the RP2350 HIL fixture (it replaced the
STM32H723 on 2026-12-10). Qualify the fixture on
clean baseline traffic at each chosen clock before using its timestamps
or injected faults. Keep the raw digital traces and measured resolution.

| Check | Pass evidence |
|---|---|
| Wire timing and watchdog | Decode cyclic and packed transfers on both buses, measure I2C HELLO duration, and time the last valid request to safe outputs and the watchdog flag. SPI may show one stale reply after the watchdog trip. |
| PWM and reversal | Measure unloaded servo command, stop and park timing on both buses. On SPI, verify the aux missed the selected zero-duty frame, then capture at least one full PWM period at zero before DIR changes. Capture enable and the watchdog-forced interval through explicit re-arm. |
| I2C recovery waveforms | Capture SDA held, SDA released during clear, SCL held, and an abort with both lines high. Verify bounded waits, at most nine clear clocks, STOP when the lines permit it, and resumed cyclic traffic. Record clear/reopen counts and recovery times. |
| Malformed peer reply | With each strap, show a malformed completed reply and a healthy reply in the same recreation window. Verify the healthy reply suppresses reopens and retains cyclic traffic. |

### M2b relocated bus backends

**Status.** Deferred. The [M2b validation](multi_controller/phase-m2b.md#validation)
used a bare ESP32-S3. Re-run the applicable checks with the relocated
ESP-IDF backends and record the firmware revision and evidence in the
[hardware log](hardware-log.md).

| Check | When | Pass evidence |
|---|---|---|
| SPI cyclic exchange and teardown | Aux Phase 12 / HIL Phase E, with the two S3 endpoints and a qualified digital fixture | Decode valid cyclic replies. On aligned clocks, match each reported CS timestamp to the falling edge for its own exchange and record the timing error and fixture resolution. Tear down with a transfer pending. The driver relinquishes DMA storage before device removal, and the bus starts and exchanges again. |
| I2C absent peer | Aux Phase 12 / HIL Phase E | An absent address increments the abort count while a healthy peer keeps exchanging with zero unexpected losses. Clear and reopen counts stay unchanged. |
| I2C held line | Aux Phase 12 / HIL Phase E | Hold SDA and SCL separately. Each raises the bus fault and triggers bounded clear attempts. After release, the controller reopens, reattaches its peers and resumes cyclic traffic. Capture the clear waveform and record recovery and reopen counts. |
| BNO055 samples and shared port claim | Next physical BNO055 session, using the [BNO055 setup](#bno055-and-gui-calibration) | Receive fresh, finite NDOF samples. Configure the aux I2C bus first and the IMU second on the same controller port with distinct GPIO pairs. The IMU refuses to start and reports the port and the aux bus's type and instance. Release the aux bus's claim and verify the IMU starts and samples again. |

### M4b2 aux link v3 on the devkit pair

**Status.** Deferred to M8. COM5 was absent during M4b2 validation on
2026-12-11 and the promotion port check on 2026-12-12. Use matching v3
main and aux images, with the driver supply off and the outputs unloaded.

| Check | When | Pass evidence |
|---|---|---|
| Two-devkit steady, reset and servo cases, disarmed | M8, when the aux devkit is available, with the [Phase 7 setup](../docs/bench.md#auxiliary-controller-phase-7) | SPI and I2C each report the matching board ID and table CRC-32 and start the requested explicit units. Verify 10,000 clean exchanges (SPI 10 MHz at 1 kHz and matched jumper I2C 100 kHz at 50 Hz), a disarmed reset that recovers cyclic, expected servo pulses on the unloaded pads and more than 1 KiB free on both aux task stacks. |

### M4 review fixes bare-board checks

**Status.** Deferred by user approval for the M4 review-fix follow-up PR (`fix_m4_review_findings` into `multi_controller-v13`). Run on an unloaded bare ESP32-S3 with matching v13 firmware and host CLI, verify restoration of the saved layout and disarmed state, and record evidence in [hardware-log.md](hardware-log.md).

| Check | Command / equipment | Pass evidence |
|---|---|---|
| `HIL-STACK-NORMAL`, `HIL-STACK-BENCH` (`test_loop_affinity.py::test_loop_affinity_link`, `test_loop_affinity.py::test_loop_affinity_bench`) | `python tools/hil.py run --suite bare --only test_loop_affinity` on unloaded ESP32-S3 | Cached fixed task handles and loop `TaskHandle_t` (`GetTaskStats`) report accurate stack marks (`> 1 KiB` free) and placement on normal and bench firmware (Finding 4). |
| `HIL-CORE-SMOKE`, `HIL-CONFORMANCE-GPIO` (`test_core.py::test_hardware_smoke`, `test_conformance.py::test_conformance_gpio`) | `python tools/hil.py run --suite bare --only test_core test_conformance` on unloaded ESP32-S3 with unconnected GPIOs | Discovery reports updated S3 `hwcaps_hash` (`0xBAD5DBE9`) and `bus.spi` local-GPIO / SPI3 3-CS limit validation passes (Finding 7). |
| `HIL-OTA` (`test_ota.py::test_ota_bench`) | Explicit production OTA bench run with matching baseline and candidate images | Streaming `AppDescriptorScanner` with 512 B `OtaService::m_scratch` passes upload and descriptor verification (Finding 5); confirmation, rollback, and `layout_invalid` auto-confirm hold-back behave as specified (Finding 3). |

### Aux equipment-dependent follow-up

These checks need equipment beyond the digital fixture. Preserve their
original outcomes and criteria separately from the Phase 7 and 12 gates.

| Check | Needs | Pass evidence |
|---|---|---|
| Nominal 400 kHz I2C | External pull-ups and the normal harness | At 400 kHz and 100 Hz, record 10,000 clean exchanges with zero overruns, a clean absent-peer window for each strap, and nominal armed reset and unloaded servo fallback. Rerun any timed fixture case whose result depends on the nominal rate. |
| Powered motor and physical ROS | Motor, encoder, driver, current-limited supply and hardware cutoff | Check encoder polarity at low duty, then SPI cascade velocity tracking. Run the physical ROS command check for state, motion tracking and disarm on teardown. |
| Powered servo | Servo and its supply | Verify physical stop and park response under power on both buses. |

### Closed-loop disarmed follow-up (Phase 8c)

The initial disarmed smoke passed on SPI and I2C on 2026-12-07. The
follow-up requires 10,000 clean full-telemetry exchanges with no loop
overruns on SPI at 10 MHz / 1 kHz and matched-rate I2C at 100 kHz / 50 Hz.
Capture the loss counters around reconfiguration. On each transport
capture COM4 stack marks at 4,096 and 3,072 configured bytes, with more
than 1 KiB free on the link loop in each run. Capture COM5 aux timing
and verify advancing control ticks with no new misses or timer errors
in the steady window. Restore firmware, the saved layout and logging.

### Powered closed-loop acceptance (Phase 12)

Complete this gate before promotion. Use the motor, encoder, driver,
current-limited supply and hardware cutoff. Start with a DriveLink loop
stack of at least 4,096 bytes. Read DriveLink stack high-water marks
via `cli task-stats` (`GetTaskStats`) and aux control timing on COM5 during every powered run. Repeat
the powered procedure with the F411 target using its corresponding
timing evidence.

| Check | Pass evidence |
|---|---|
| Step and mode changes on SPI and I2C | Record both transports' closed-loop velocity and position responses and compare with the local cascade using the same motor and limits. Show bounded duty and a fresh command after each mode switch. |
| Live gains, watchdog and link loss | Confirm a new run uses the acknowledged gains. Record PWM and driver enable going low after watchdog and link loss while moving, with outputs held off until explicit re-arm and a fresh command. |
| Tune and ROS | Discover the controller by descriptor names, record a Tune run and commanded ROS tracking, then show disarmed teardown. |

## Board state

On 2026-12-12, M5 left the main S3 (`1cdbd446ff38`) on COM3 with normal core v13
firmware `0.3.2+g24f42cb` (ELF `25a0302788389f516531b39262bdb1ac6d7a7b239613227e3a6561aed4f7ac00`,
`CONFIG_ESP_CONSOLE_NONE=y`, `CONFIG_ESP_CONSOLE_SECONDARY_NONE=y`,
`CONFIG_USJ_ENABLE_USB_SERIAL_JTAG=y`) and the original saved `1000/100 Hz`
loops-only layout, disarmed. COM4 no longer carries a firmware console (native
USB stays active for `jtag.py` and flashing); `C:\hil\bench.local.toml` was
updated to drop `boards.main.console` and the `"console"` tag. COM5 was absent.
The [hardware log](hardware-log.md) records the M5 `bare-bench` (`26` pass, `1`
pass-after-rerun `test_motor_mock_stall`, `1` deferred `test_ota_bench`) and
`jtag.py info` runs.

On 2026-12-11, M4b2 left the main S3 on COM3 with normal core v13 firmware
`0.3.2+g89fda5e` (build `3cea0ddee64d97f07`) and the original saved
1,000/100 Hz loops-only layout, disarmed. COM4 provided the console. COM5
was absent. The [hardware log](hardware-log.md) records the three main S3 runs.

On 2026-12-11, M4b1 left the main S3 on COM3 with normal core v13 firmware
`0.3.2+gd84cd7a` (build `c94be4495398ae25`; the uncommitted changes were
plans and the guide only) and the original saved layout, disarmed, with
`diag.stack_log_s` at 30 s. The bare-bench suite passed 27 cases and the
UART campaign 22. The explicit-unit pool and frequency checks passed, and
with a 13-module layout saved `main` kept 2072 B and `core_cfg` 2460 B free.
Explicit-image OTA stays in M4c, and the aux pair check moves to M4b2. See
the [hardware log](hardware-log.md).

On 2026-12-11, M4a left the main S3 on COM3 with normal core v13 firmware
`0.3.2+g1cec209` (ELF `cb157422dbe06d24`) and the original saved layout,
disarmed. COM4 remains the console. The bare suite and standalone UART
campaign each passed 22 cases. The S3 ROM loader answered on COM3 after
`REBOOT_TO_LOADER`. Explicit-image OTA stays in M4c. See the
[hardware log](hardware-log.md).

On 2026-12-10, M3b left the main ESP32-S3 on COM3 with normal firmware
`0.3.2+gfef0a2e` (ELF `3b4cbe33fee49383`) and COM4 available for the console.
The bare suite passed 22 cases, with pins now checked on the hwcaps S3
devkit board (GPIO 19 still refused). The runner verified the saved layout,
disarm and refusal of the bench crash command. The explicit-image OTA case
stays in M4c. See the [hardware log](hardware-log.md).

On 2026-12-10, M2b left the main ESP32-S3 on COM3 with normal firmware
`0.3.2+gbc05c43` (ELF `6cc09fa5d807cb2f`) and COM4 available for the console.
The bare and standalone UART campaigns each passed 22 cases. The runner
verified the saved layout, disarm and refusal of the bench crash command.
The explicit-image OTA case stays in M4c. See the [hardware log](hardware-log.md).

On 2026-12-10, M2a left the main ESP32-S3 on COM3 with normal firmware
`0.3.2+g29b00b3` (ELF `c4d1798b93b5af10`) and COM4 available for the console.
The runner verified the saved layout, disarm and refusal of the bench crash
command. The bare and standalone UART campaigns each passed 22 cases. The
explicit-image OTA case stays in M4c. See the [hardware log](hardware-log.md).

On 2026-12-10, M1 left the main ESP32-S3 on COM3 with normal firmware
`0.3.2+gd496b15` (ELF `43a48e7f516f4f35`), the saved layout restored and
the board disarmed. The normal image refused the bench crash command.
The bare suite passed 22 cases. The explicit-image OTA case remains in
M4c's S3 gate for confirmation, interrupted update and rollback with the
saved layout preserved. See the [hardware log](hardware-log.md).

Phase 7 on 2026-12-06 left COM3 (`1cdbd446ff38`) on normal DriveLink
`0.3.1+gb9fdadc` (build `841ff1adbe3fddf5`, core v12), disarmed
with the original loops-only layout, control at 1,000 Hz and sensor at
100 Hz. COM4 enumerated as its native USB console. COM5
(`1cdbd446eba8`) was returned to the production SPI build
`1d831bd5` at node 0. Both bus harnesses are connected. Both
devkits are bare. See the [hardware log](hardware-log.md) and
[bench ports](../docs/bench.md) for the restore evidence and port mapping.

Phase 8a restored both of those firmware images and the saved loops-only
layout, with DriveLink disarmed. COM3 and COM5 enumerated and the native
COM4 console was absent after the run. See the [hardware log](hardware-log.md).

Phase 8b verified both original flash images after its two-bus regression.
COM3 returned to the saved disarmed layout and COM5 to the original SPI
image. See the [hardware log](hardware-log.md).

Phase 8c verified both original flash images after the disarmed closed-loop
smoke. COM3 returned to the saved disarmed loops-only layout at 1,000/100 Hz.
COM5 returned to its original SPI image. The harness remained bare.

On 2026-12-08 the Phase A1 normal image was written to the main board
through its native USB port, COM4. Flash verification passed. The latest
COM3 smoke campaign verified firmware `0.3.2+gec1f566.dirty`, build
`2c0f9bdb8a8b9527`, and a disarmed loops-only layout at 1,000/100 Hz with
idle groups after every run. COM3 and COM5 enumerated after the campaign.
The Phase A2 pytest bench run on COM3 (`5B5E053328`) verified the same
firmware and disarmed 1,000/100 Hz loops-only layout after cleanup; COM4 and
COM5 were absent during the A2 run. See the [hardware log](hardware-log.md).

A WeAct MiniSTM32H723 V1.2 (STM32H723VGT6, Device ID `0x483`, SN `357334493035`) is on the bench for multi-controller support ([roadmap](multi_controller/roadmap.md)). On 2026-12-11, M6 (`88f6e0d`) read default option bytes (`RDP=0xAA`, `TCM_AXI_SHARED=0x0`, `IWDG1_SW=0x1`, `BOOT_CM7_ADD0=0x8000000`), flashed `drivelink_h723_loader` (`0x08000000`) and `drivelink_h723_app` (`0x08020000`) via ROM USB DFU (`tools/bench_fw.py h723`), verified all 7 bring-up checks (`LoaderNoValidApp` 2 blinks, `NRST` and `-s 0x08000000` boot paths, USB power-cycle POR/BOR SRAM4 guard, K1 `UDF #0` 7 blinks + `NRST` recovery, and K1 `>= 2 s` software jump to `0x1FF09800` staying in DFU past ~4 s IWDG), and left the board bare running the healthy `1 Hz` heartbeat app. On 2026-12-12, the M6 review-fix branch (`multi_controller-phase-m6-review`) re-verified all 6 H723 checks (including M4 scoped `--app-only --erase` `[1 7]` and M5 loader self-reset + `isPeripheralResetClean()`) and left the board bare running the healthy `1 Hz` heartbeat app. See [hardware-log.md](hardware-log.md).


## M7a H723 USB CDC and recovery

Deferred to the next H723 bench session. Windows did not enumerate the
H723 in CDC or ROM DFU or expose the expected S3 bench COM ports during
M7a validation. No board was flashed. Follow the
[M7a bench steps](../docs/bench.md#m7a-cdc-and-startup-recovery).

- H723 loader holds on the third early fault and on the third early hang.
  Confirm the corresponding LED patterns, NRST retries and K1 or BOOT0 DFU.
- The normal image starts without a USB host. On Windows, verify UID and
  descriptors and complete 100 valid idle pings with DTR clear and no losses.
  Record RTT and prove that an old partial frame or reply cannot cross a
  reset or suspend/reconnect. Restore the normal image and verify it boots.
- Confirm over 1 KiB of free stack on each H723 task. If no SWD probe is
  available, measure the high-water marks through M7c structured diagnostics.
- Repeat the S3 bare-board checks for the shared Link, including the
  firmware protocol smoke, and verify restoration. Revisit these before
  M7c qualification if the S3 bench remains unavailable.
