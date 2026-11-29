# Add and calibrate an RC servo

You need a standard positional [RC servo]({{base}}concepts/glossary/) (analog or digital, 50 to 333 Hz), an external current-limited 5 V supply (or your servo’s rated voltage), and the app connected to a disarmed board. Keep the servo horn removed or free to turn across its full stroke. At the end you’ll move the servo to target angles in radians, calibrate its endpoints and soft limits, test `park` and `release`, and save the configuration.

> **Safety.** Before wiring or moving any actuator, disconnect USB and switch off all power supplies. Lift any wheels on the board clear of the ground, remove the servo horn or keep its sweep clear of mechanical stops and hands, use a current-limited external supply for the servo, keep a low duty cap on any DC motors, and keep one hand on the power switch. If anything moves unexpectedly, select **DISARM** or press **Esc**, and cut servo power if needed.

## Wire the servo

1. With USB unplugged and the external supply off, wire the servo using the [servo pin table]({{base}}pc/wire/#servo-pins). Connect the servo signal wire to a free output-capable [GPIO]({{base}}concepts/glossary/) (for example GPIO 14), connect servo V+ to the external 5 V supply, and tie the supply ground to ESP ground.
2. Never power a servo from the ESP32-S3’s 3V3 rail or USB 5V pin. Leave the external 5 V supply off until the layout is saved.
3. Reconnect USB and open the DriveLink app. Confirm the board connects and shows as disarmed.

## Add the `actuator.servo_pwm` instance

`actuator.servo_pwm` is a standalone directly-commanded actuator. It does not wire into `controller.cascade_pid`, and it runs in either a real-time or non-real-time [loop]({{base}}concepts/modules/). On the ESP32-S3, it uses the [LEDC]({{base}}concepts/glossary/) peripheral rather than the DC motor timers, so up to 8 servos can share up to 4 PWM frequencies without competing with DC motors.

1. Open **Layout** and select **Add → Instance**. Choose `actuator.servo_pwm`, enter a label such as `pan_servo`, and pick a loop (for example the control loop or the sensor loop). The instance should appear staged under that loop.
2. Select **pan_servo** and open **Params**. Set `pwm_pin` to your chosen GPIO (for example `14`). Keep `pwm_freq_hz` at `50` for standard analog servos, or raise it up to `333` Hz only if your digital servo’s datasheet supports higher refresh rates. Press **Enter** after each value. Both settings should show pending changes that require a reboot.
3. Keep `min_pulse_us` at `1000`, `max_pulse_us` at `2000`, and `disarm_mode` at `stop_pwm` for the first test. Those conservative defaults avoid jamming the servo against its mechanical end-stops.
4. Select **Review**, check the staged instance and pin, then select **Save and reboot**. When the app reconnects, **pan_servo** should be running in **Layout** and the board should be disarmed.
5. With **pan_servo** selected in **Layout**, check its **Signals** card. Because `disarm_mode` is `stop_pwm`, `output_active` should be `false` and `applied_pulse_us` should read `0`.

## Arm and send a first position command

1. Open **Monitor**. In the signal list, select `target_position`, `applied_position`, `applied_pulse_us`, `output_active`, and `waiting_for_command` under **pan_servo**. Live traces should appear.
2. In **Manual command**, select **Command another input**, then choose `position_sp` for **pan_servo**. Angles are in **radians** (`0` rad is center, and `±1.57` rad is about `±90°`). Turn **Latch** on if you want the servo to stay where you move the slider; with **Latch** off, releasing the slider ramps the command back to `0` rad.
3. Check that the servo horn and any wheels on the board are clear, turn on the external 5 V supply with its current limit set, and keep one hand on the power switch.
4. Select **ARM**. The status bar should show armed, `waiting_for_command` should become `true`, and in `stop_pwm` mode the horn should stay limp (`output_active` stays `false`). Any pre-arm value is cleared on arm so the servo does not jump before you send a fresh command.
5. Drag the `position_sp` slider gently to `0` rad, then move it slightly positive and negative (for example `+0.3` and `-0.3` rad). `waiting_for_command` should turn `false`, `output_active` should turn `true`, `applied_pulse_us` should move around `1500` µs (at `0` rad), and the horn should track the slider.
6. Select **DISARM** and confirm the status returns to disarmed and `output_active` returns to `false`. If positive `position_sp` moved the horn the wrong way, set `invert` to `true` in **Layout → Params** while disarmed, then repeat the low-angle test.

## Calibrate endpoints, soft limits, `trim`, and `max_speed`

Only `trim` and `max_speed` can be edited while armed. All calibration, soft-limit, `invert`, `disarm_mode`, and `park_position` parameters are `locked_while_armed`, so disarm before editing them.

1. **Endpoints (`min_pulse_us`, `max_pulse_us`, `min_angle`, `max_angle`).** The defaults (`1000` to `2000` µs mapped to `-1.5708` to `+1.5708` rad) keep most servos safely inside their mechanical travel. Many RC servos accept wider pulses (within the allowed `300` to `2700` µs range), but commanding past a mechanical end-stop can stall the servo and overheat it. While disarmed, widen `min_pulse_us` or `max_pulse_us` in small steps (for example 50 to 100 µs at a time), arm, command that end, and check that the servo moves cleanly without buzzing or spiking supply current. Set `min_angle` and `max_angle` to the physical angles in radians reached at those pulses.
2. **Soft limits (`limit_min`, `limit_max`).** While disarmed, set `limit_min` and `limit_max` inside `[min_angle, max_angle]` to keep a linkage or bracket away from physical obstructions. All commanded `position_sp` and `park_position` values clamp to `[limit_min, limit_max]`.

   > **Note.** The board checks your calibration and limit parameters together: `min_pulse_us < max_pulse_us`, `max_pulse_us` strictly shorter than one PWM period (`1,000,000 / pwm_freq_hz` µs), `min_angle < max_angle`, `min_angle <= limit_min <= limit_max <= max_angle`, and `park_position` must be finite. If any check fails, the board raises `actuator_servo_pwm.ConfigInvalid`, forces PWM output low (even in `hold_park`), and blocks **ARM** until you fix the values.

3. **Fine center (`trim`).** While armed, command `0` rad and adjust `trim` (`-0.5` to `0.5` rad) in **Layout → Params** until the horn aligns with your mechanical center. The resulting pulse is always clamped inside `[min_pulse_us, max_pulse_us]`, so `trim` cannot overdrive your calibrated endpoints.
4. **Slew-rate limiting (`max_speed`).** To smooth rapid moves, set `max_speed` in `rad/s` (between `0` and `100`; `0` disables limiting). When energizing from an unpowered state (such as the first command after `stop_pwm` or `release`), the first tick snaps directly to the target because the servo’s physical angle is unknown while unpowered; later target changes slew smoothly at `max_speed`. Confirm on **Monitor** that `applied_position` ramps cleanly toward `target_position`.

## Use `park` and `release` actions

1. Disarm, then set `park_position` (in radians, inside `[limit_min, limit_max]`) to a safe rest angle—for example `0` rad.
2. Arm the board, open **Layout**, select **pan_servo**, and scroll to the **Actions** card.
3. Select **Run** on `park`. `waiting_for_command` should clear, `output_active` should be `true`, and the servo should move to `park_position` (slewing at `max_speed` if already energized).
4. Select **Run** on `release`. PWM pulses should stop immediately (`output_active` becomes `false`, `applied_pulse_us` drops to `0`), and `waiting_for_command` should return to `true` until a fresh `position_sp` command or `park` arrives.

Both `park` and `release` only work while armed; running either while disarmed is refused with `NotArmed`.

## Choose `disarm_mode` and failsafe behavior

While disarmed, choose how the servo behaves when the board is disarmed or stops on a watchdog timeout or loop stall:

| `disarm_mode` | Behavior while disarmed and on normal stops | When to use it |
| --- | --- | --- |
| `stop_pwm` (default) | Stops PWM pulses and forces the output pin low (`output_active` is `false`). Standard servos go limp. | Best default for most mechanisms so you can move the horn by hand and avoid heating a stalled servo. |
| `hold_park` | Drives the `park_position` pulse continuously while disarmed and on DISARM, watchdog timeout, or loop stall. | Use when a mechanism must hold a safe rest pose (such as a brake or latch) while disarmed. Remember the servo stays powered and energized while disarmed. |

> **Safety.** On `DriverFault`, `ConfigInvalid`, or shutdown, PWM is **always** forced low regardless of `disarm_mode`. In `hold_park` mode, the servo keeps holding `park_position` across **ARM** (`waiting_for_command` becomes `true`), and the first new command slews smoothly away from `park_position` when `max_speed > 0`.

## Save the configuration

1. Select **DISARM** and confirm the board is disarmed.
2. Select **Save** and check that **Unsaved** clears.
3. Switch off the external 5 V supply before unplugging or changing any servo wires.

Continue to [Update firmware]({{base}}pc/update/) when a newer DriveLink release is available, or check [Troubleshooting]({{base}}troubleshooting/#an-rc-servo-does-not-move-or-fails-to-start) if the servo did not respond as expected.
