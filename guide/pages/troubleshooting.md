# Troubleshooting and FAQ

Start with what you see in the app, agent, or ROS terminal. Keep motor power off while checking wiring or a fault. After a fix, verify the device state before allowing motion.

## No serial port or a protocol mismatch

- **No serial port.** Try a known data cable in the board’s USB-to-UART connector. The native USB connector carries the firmware console. Close anything already using the port. In Ubuntu, check your serial permissions in [Connect and tour]({{base}}pc/connect/). On the Pi, see the [UART checks](#the-pi-uart-does-not-work).
- **Protocol mismatch.** Compare the app, firmware, and agent releases. Use a matched set from [Downloads]({{base}}downloads/). When the GUI can still connect for an update, follow [Update firmware]({{base}}pc/update/). For a first flash or incompatible firmware, follow [Flash in the browser]({{base}}flash/) and read the erase warning.
- **Unreachable after a serial link change.** Press **Reset** or power-cycle the board once so any unconfirmed baud or pin trial reverts to the previous link, then connect with **Baud** set to **Auto**. If a confirmed link is unreachable, erase the NVS partition over USB with `esptool` to return to **921600** on **GPIO 43/44** (warning: erasing NVS clears all saved settings, layout, and device name). Firmware older than core v12 ignores stored link settings and always starts at **921600** on **GPIO 43/44**.

## Arm is refused

> **Safety.** Keep the wheels off the ground, use a current-limited supply, set a low duty cap, and keep one hand on the power switch before retrying ARM.

Use the app’s status and diagnostics or the ROS log to identify the refusal. See the [status and diagnostic codes]({{base}}reference/codes/) for a numeric code.

| What you see | What to check |
| --- | --- |
| Device metadata or status is still loading | Wait for **Device** to finish loading. If status stays unavailable, reconnect and check the serial or agent link. |
| Fault latched (`FaultLatched`) | Fix the cause, confirm that no active fault condition remains, then acknowledge it. |
| Stop still in progress (`DisarmRaced`) | Wait for the previous disarm to settle. Confirm the device is safely disarmed before a deliberate new attempt. |
| Device is starting or stopping (`NotAtBoot`) | Wait for the app to reconnect and the running loops to appear in **Device**. |
| Safe mode (`SafeMode`) | Check the boot diagnostics and saved layout. Follow [Arming and faults]({{base}}concepts/safety/) to correct the cause before leaving safe mode. |
| Invalid layout (`LayoutInvalid`) | Fix the reported layout problem in **Layout**. Review the loop, pins, and connections before saving and rebooting. |
| Reboot required (`RebootPending`) | Review pending edits, save them, and reboot while disarmed. Reconnect and confirm the active layout. |
| Serial link trial active (`LinkTrialActive`) | Open **Device → Device settings** and select **Confirm link**, or wait for the trial timer to revert to the previous link. |
| Firmware update active (`OtaActive`) | Finish or cancel the update using the app. Wait until the update reports its outcome. |
| Firmware update awaits confirmation (`OtaPendingConfirm`) | Check the [firmware update]({{base}}pc/update/) status and resolve the update before trying to arm. |
| Instance failed to start (`StartFailed`) | Find the failed instance in **Layout**. Check the device diagnostic, its configured pins, and its dependencies. |
| An active diagnostic blocks arming (`BlocksArm`) | Find the active diagnostic and fix its cause before acknowledging a fault or retrying. |
| No configured command group (`NoCommandGroup`) | Prepare an input in **Monitor → Manual command**, or check the expected ROS hardware and controllers. |
| Agent denies control (`LeaseRequired`) | Check **Clients and lease**. Coordinate the handoff and use [Take lease]({{base}}pi/control/) when safe. |
| Agent is clearing an earlier lease’s commands (`Busy` after a handoff) | Confirm the new holder and wait for cleanup to finish before retrying. |
| The GUI says another owner armed the device | Coordinate with the owner, stop motion, and disarm before trying to arm from this window. |
| Command keepalives are still pending or blocked | Wait for the app to finish setting up its command groups. If the check stays blocked, read the detail on **Device** and close any unused client holding group slots. |

## A loop or instance limit is reached

If **Add** on **Layout** is unavailable and says something like **4 of 4 loops: remove a loop first**, the layout has used up a capacity limit. Raise the matching limit in [Device settings]({{base}}pc/settings/), then save and reboot. A limit below what the layout already uses is refused.

## A wheel or encoder runs backwards

Disarm first. If a positive command turns the wheel backwards, check the motor mapping and the actuator’s `invert` parameter. If the wheel turns forward but its position or velocity is negative, check the encoder’s `invert` parameter. If feedback stays at zero, check the encoder’s power, signals, and joint mapping. Repeat the safe [first-spin check]({{base}}pc/first-spin/) after each change.

## An RC servo does not move or fails to start

Check the diagnostic entries on **Device** and the servo’s signals in **Layout** or **Monitor**. Keep the servo horn clear and switch off the external 5 V supply before touching wiring.

| Symptom | What to check |
| --- | --- |
| `actuator_servo_pwm.InitFailed` with `arg0 = 1` | `pwm_pin` is unset (`0xFF`). Set a free output-capable GPIO in **Layout → Params**, then **Save and reboot**. |
| `actuator_servo_pwm.InitFailed` with `arg0 = 2` (`ESP_ERR_NOT_FOUND` or invalid arg) | All 8 LEDC channels or all 4 shared frequency timers are in use, or `pwm_pin` is invalid or already claimed. Servos at the same `pwm_freq_hz` share one timer, so align `pwm_freq_hz` across servos or free a channel/pin, then **Save and reboot**. |
| `actuator_servo_pwm.ConfigInvalid` (blocks **ARM** and forces output low even in `hold_park`) | A cross-parameter check failed. While disarmed, verify `min_pulse_us < max_pulse_us`, `max_pulse_us` is strictly shorter than one PWM period (`1,000,000 / pwm_freq_hz` µs — for example `3,003` µs at `333` Hz), `min_angle < max_angle`, `min_angle <= limit_min <= limit_max <= max_angle`, and `park_position` is finite. The diagnostic clears automatically once the parameters are valid. |
| Horn stays limp right after selecting **ARM** | Normal in the default `stop_pwm` mode. On **ARM**, the servo sets `waiting_for_command = true` and discards stale pre-arm values so the horn does not jump. Send a fresh `position_sp` command in **Monitor → Manual command** or run `park` in **Layout → Actions**. If it still does not move, verify the external 5 V supply is on, ESP and supply grounds are shared, and `output_active` turns `true` with a non-zero `applied_pulse_us`. |
| `release` or `park` action refused with `NotArmed` (`WrongState`) | Both actions only run while the board is armed. Select **ARM** first, then run `park` or `release` from **Layout → Actions**. |
| `actuator_servo_pwm.DriverFault` (disarms and forces output low even in `hold_park`) | An LEDC write or stop call failed. Inspect **Device** diagnostics and power/ground stability, wait for the active condition to clear (or reboot if it persists), and acknowledge the fault before arming again. |
| `controller.cascade_pid` refuses to wire to `actuator.servo_pwm` | Expected. `actuator.servo_pwm` is a standalone directly-commanded actuator with its own internal position loop; command `position_sp` directly instead of wiring a controller to it. See [Add and calibrate an RC servo]({{base}}pc/servo/). |

## A fault or watchdog stop appears

Open **Device** and note the diagnostic source and code. Look it up in [Diagnostic codes]({{base}}reference/codes/#diagnostic-codes). Investigate the cause before acknowledging the fault. A watchdog stop means fresh commands stopped arriving. Check the command publisher, the lease, and the serial or network connection before another run. In ROS 2, use the [recovery procedure]({{base}}ros/recover/).

## The Pi UART does not work

- Compare the port listing with [Pi setup]({{base}}pi/prepare/). Choose `/dev/ttyAMA0` for GPIO 14 and 15. The Pi 5’s `/dev/ttyAMA10` is the separate debug connector.
- Check that the serial login service and console leave the UART free. In `/etc/drivelink/agent.json`, check the selected endpoint and leave `"baud": "auto"` (or match the board’s confirmed baud rate).
- With power off, check that TX goes to RX in both directions and the boards share ground. Check that the Pi and the USB bridge cannot drive the ESP’s RX pin together. See [Pi wiring]({{base}}pi/wire/). After restarting the agent, recheck the device list and service journal.

## Agent discovery and connection

| Symptom | What to do |
| --- | --- |
| Agent missing from **Found on the network** | Check that both computers are on the same trusted LAN. Enable **Find agents on the network** in **Settings**, then use **Search again**. Check that the agent listens on the LAN and mDNS on UDP 5353 is available. |
| Agent is unreachable | Type its address in the **Agent** tab. Check the bind address, TCP port 47620, and whether a firewall or network isolation prevents the connection. |
| Token refused | Copy the current token from the Pi and retry **List devices**. Replace any stale remembered token. |
| Agent is incompatible | Update the app or the agent to a matching release. |
| Device still offline | Verify the selected alias, [UART or USB endpoint]({{base}}pi/agent/), and service logs. |
| A lease is held by another client | Watch as an observer or ask that client to [release control]({{base}}pi/control/). A takeover stops the current holder and disarms the device. |

## ROS hardware is in ERROR

Check `/diagnostics` and the controller manager log for the event that stopped the component. A disarm during motion, stale measurements, loss of the lease, a device reboot, or a lost agent connection can stop it. Fix the cause and [recover deliberately]({{base}}ros/recover/). An observer can still read the device while the drive is stopped.

## ROS topics are missing or silent

If the launch is running but a terminal sees no messages, check that both terminals loaded the same ROS environment and use the same `ROS_DOMAIN_ID`. DDS is the middleware that discovers and delivers ROS messages. Check that both processes permit discovery on the intended network. When all ROS processes run on the same WSL machine with Fast DDS, you can use shared memory. Close the running ROS processes and set the option in each terminal before relaunching.

~~~sh
export FASTDDS_BUILTIN_TRANSPORTS=SHM
~~~

Run the [topic checks]({{base}}ros/example/#start-and-verify) again. Joint state and IMU should each produce a message.
