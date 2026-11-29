"""End-to-end smoke test for `actuator.servo_pwm` on vdev or a physical board.

--modules vdev (default): exercises `actuator.servo_pwm` against drivelink-vdev
(via --vdev <path> or an already-running --endpoint tcp://... / serial://...).

--modules real: runs against a physical ESP32-S3 over serial:// only.
  --no-servo          bare bench board without a physical servo attached;
                      supports --pool-check (8 channels / 4 frequency timers).
  --confirm-first-run required when driving a real pin with a servo attached
                      (ensure safe travel limits, clear mechanical path, and
                      appropriate pulse bounds --min-us/--max-us).

Requires a clean loops-only layout with idle groups and restores the original
saved layout and settings on exit.
"""
import argparse
import json
import math
from pathlib import Path
import subprocess
import sys
import tempfile
import time
from motor_smoke import Device, POOL_PINS, loop0_overruns, preflight, restore, set_rates

SERVO = 0x23  # 35: actuator.servo_pwm

# Wire item IDs (protocol/defs/actuator.servo_pwm.yaml).
P_PWM_PIN = 1
P_PWM_FREQ_HZ = 2
P_MIN_PULSE_US = 3
P_MAX_PULSE_US = 4
P_MIN_ANGLE = 5
P_MAX_ANGLE = 6
P_LIMIT_MIN = 7
P_LIMIT_MAX = 8
P_INVERT = 9
P_DISARM_MODE = 10
P_PARK_POSITION = 11
P_TRIM = 12
P_MAX_SPEED = 13

S_TARGET_POSITION = 256
S_APPLIED_POSITION = 257
S_APPLIED_PULSE_US = 258
S_OUTPUT_ACTIVE = 259
S_WAITING_FOR_COMMAND = 260

I_POSITION_SP = 512

A_RELEASE = 768
A_PARK = 769

# Expected 5 distinct frequencies within 50..333 Hz for the 4-timer pool test.
POOL_FREQS = [50, 100, 150, 200, 333]

# Calibration and soft limits used during functional checks:
# min_angle/max_angle = [-1.2, +1.2] rad, limit_min/limit_max = [-1.0, +1.0] rad.
# That makes soft-limit clamping (at +/-1.0) distinct from calibration ends
# (+/-1.2) while allowing live trim (+/-0.5) to exercise pulse-width clamping.
CAL_MIN_ANGLE = -1.2
CAL_MAX_ANGLE = 1.2
SOFT_MIN_ANGLE = -1.0
SOFT_MAX_ANGLE = 1.0


def expected_pulse_us(pos, min_us, max_us, min_angle=CAL_MIN_ANGLE, max_angle=CAL_MAX_ANGLE,
                      trim=0.0, invert=False):
    u = (pos + trim - min_angle) / (max_angle - min_angle)
    u = max(0.0, min(1.0, u))
    if invert:
        u = 1.0 - u
    return min_us + u * (max_us - min_us)


class ServoIO:
    """Command group 0 (position_sp) and subscription group 0 (5 servo signals + loop timing)."""

    def __init__(self, cli, instance, loop_rate, trace):
        self.cli = cli
        self.instance = instance
        self.counter = 0
        self.trace = trace
        self.base = f'{SERVO}:{instance}'
        cli('cmd-config', 0, 0, f'{self.base}:{I_POSITION_SP}')
        signals = [f'{self.base}:{sig}' for sig in (
            S_TARGET_POSITION, S_APPLIED_POSITION, S_APPLIED_PULSE_US,
            S_OUTPUT_ACTIVE, S_WAITING_FOR_COMMAND)] + ['5:0:259', '5:0:257']
        cli('sub-config', 0, 0, max(1, loop_rate // 50), *signals)

    def command(self, values=None):
        self.cli('cmd-send', 0, self.counter & 65535, *(values or []))
        self.counter += 1

    def sample_frame(self):
        frame = self.cli('sub-stream', 0)
        self.trace.append(frame['typed_values'])
        return frame

    def wait_sample(self, predicate, timeout=3.0, keepalive=False, command_values=None):
        deadline = time.monotonic() + timeout
        last = None
        while True:
            if command_values is not None:
                self.command(command_values)
            elif keepalive:
                self.command()
            last = self.sample_frame()
            if predicate(last):
                return last
            if time.monotonic() >= deadline:
                raise AssertionError(('servo signal condition not reached', last))
            time.sleep(.02)

    def wait_watchdog(self):
        time.sleep(1.2)
        deadline = time.monotonic() + 2.5
        observed = []
        while True:
            status = self.cli('status')
            observed.append(status)
            if status['arm_state'] != 1 or time.monotonic() >= deadline:
                break
            time.sleep(.05)
        assert status['arm_state'] == 0 and status['last_disarm_reason'] == 2, {
            'count': len(observed), 'last_frames': observed[-3:]}


def check_discovery(cli):
    types = {t['type']: t for t in cli('types')}
    assert SERVO in types, ('actuator.servo_pwm missing from types', types)
    servo_type = types[SERVO]
    assert servo_type['name'] == 'actuator.servo_pwm', servo_type
    assert servo_type['loop_mask'] == 3, servo_type  # realtime: any

    items = {i['name']: i for i in cli('items', SERVO)}
    expected_params = {
        'pwm_pin', 'pwm_freq_hz', 'min_pulse_us', 'max_pulse_us',
        'min_angle', 'max_angle', 'limit_min', 'limit_max', 'invert',
        'disarm_mode', 'park_position', 'trim', 'max_speed',
    }
    expected_signals = {
        'target_position', 'applied_position', 'applied_pulse_us',
        'output_active', 'waiting_for_command',
    }
    expected_inputs = {'position_sp'}
    expected_actions = {'release', 'park'}
    assert expected_params <= set(items), expected_params - set(items)
    assert expected_signals <= set(items), expected_signals - set(items)
    assert expected_inputs <= set(items), expected_inputs - set(items)
    assert expected_actions <= set(items), expected_actions - set(items)
    for name in expected_params:
        assert items[name]['kind'] == 0, items[name]
    for name in expected_signals:
        assert items[name]['kind'] == 1, items[name]
    assert items['position_sp']['kind'] == 2 and (items['position_sp']['flags'] & 16), items['position_sp']
    for name in expected_actions:
        assert items[name]['kind'] == 3 and items[name]['runs_in'] == 1, items[name]

    disarm_enum = {e['name']: e['value'] for e in cli('enums', SERVO, P_DISARM_MODE)}
    assert disarm_enum == {'stop_pwm': 0, 'hold_park': 1}, disarm_enum

    codes = {(c['source'], c['code']): c for c in cli('codes')}
    assert (SERVO, 1) in codes and codes[(SERVO, 1)]['name'] == 'InitFailed', codes
    assert (SERVO, 2) in codes and codes[(SERVO, 2)]['name'] == 'DriverFault', codes
    assert (SERVO, 3) in codes and codes[(SERVO, 3)]['name'] == 'ConfigInvalid', codes
    print('PASS servo discovery: type 0x23, params, signals, position_sp, release/park actions, diag codes',
          flush=True)


def find_diag(cli, code, instance=None):
    for entry in cli('diag-entries'):
        if entry['source'] == SERVO and entry['code'] == code:
            if instance is None or entry['instance'] == instance:
                return entry
    return None


def wait_diag_active(cli, code, instance, expected_active, timeout=3.0):
    deadline = time.monotonic() + timeout
    last = None
    while True:
        last = find_diag(cli, code, instance)
        active = bool(last and (last['state'] & 2))
        if active == expected_active:
            return last
        if time.monotonic() >= deadline:
            raise AssertionError(('diag active state mismatch', code, instance, expected_active, last))
        time.sleep(.02)


def run_functional(cli, args, trace):
    info, original, refs, settings = preflight(cli)
    created = []
    try:
        # 1. Discovery
        check_discovery(cli)

        # 2. Unset-pin failure (InitFailed stage 1, ARM refused with StartFailed)
        inst = cli('add', SERVO, 'servo_smoke', 0)['instance']
        created.append((SERVO, inst))
        base = f'{SERVO}:{inst}'
        set_rates(cli, info, args.loop_rate)
        cli.reboot()
        rec = next(r for r in cli('instances') if r['type'] == SERVO and r['instance'] == inst)
        assert rec['state'] == 1, ('unset pwm_pin must fail start', rec)
        init_entry = find_diag(cli, 1, inst)
        assert init_entry is not None and (init_entry['state'] & 1), ('expected InitFailed diag', cli('diag-entries'))
        cli('cmd-config', 0, 0)
        refused = cli('arm', code=5)
        assert refused['result'] == 9 and refused['detail'] == 32, ('expected Fault/StartFailed', refused)
        cli('cmd-clear', 0)
        print('PASS unset-pin failure: InitFailed raised and ARM refused (StartFailed)', flush=True)

        # 3. Valid config, stop_pwm disarmed behavior & ARM waiting_for_command
        # Set reboot_required params first so the instance starts, then set
        # calibration/limit params (separate domain) and verify persistence.
        cli('set', f'{base}:{P_PWM_PIN}={args.pwm_pin}', f'{base}:{P_PWM_FREQ_HZ}={args.pwm_freq}')
        cli.reboot()
        rec = next(r for r in cli('instances') if r['type'] == SERVO and r['instance'] == inst)
        assert rec['state'] == 0, ('servo instance failed to start', rec)

        cli('set',
            f'{base}:{P_MIN_PULSE_US}={args.min_us}',
            f'{base}:{P_MAX_PULSE_US}={args.max_us}',
            f'{base}:{P_MIN_ANGLE}={CAL_MIN_ANGLE}',
            f'{base}:{P_MAX_ANGLE}={CAL_MAX_ANGLE}',
            f'{base}:{P_LIMIT_MIN}={SOFT_MIN_ANGLE}',
            f'{base}:{P_LIMIT_MAX}={SOFT_MAX_ANGLE}',
            f'{base}:{P_INVERT}=false',
            f'{base}:{P_DISARM_MODE}=0',
            f'{base}:{P_PARK_POSITION}=0',
            f'{base}:{P_TRIM}=0',
            f'{base}:{P_MAX_SPEED}=0')
        cli.reboot()
        rec = next(r for r in cli('instances') if r['type'] == SERVO and r['instance'] == inst)
        assert rec['state'] == 0, ('servo instance failed after config save/reboot', rec)
        persisted = cli('get', f'{base}:{P_PWM_PIN}', f'{base}:{P_PWM_FREQ_HZ}',
                        f'{base}:{P_MIN_PULSE_US}', f'{base}:{P_MAX_PULSE_US}')['typed_values']
        assert persisted == [args.pwm_pin, args.pwm_freq, args.min_us, args.max_us], persisted

        io = ServoIO(cli, inst, args.loop_rate, trace)
        f = io.wait_sample(lambda fr: fr['typed_values'][3] is False and fr['typed_values'][4] is False)
        assert f['typed_values'][2] == 0.0, f
        assert f['typed_values'][0] == 0.0 and f['typed_values'][1] == 0.0, f

        # Send a pre-ARM setpoint; ARM must discard stale receipts and wait.
        io.command([0.5])
        cli('arm')
        f = io.wait_sample(lambda fr: fr['typed_values'][4] is True and fr['typed_values'][3] is False,
                           keepalive=True)
        assert f['typed_values'][2] == 0.0 and f['typed_values'][1] == 0.0, f
        print('PASS stop_pwm disarmed state and ARM waiting_for_command', flush=True)

        # 4. Commanding, calibration, soft limits, locked-while-armed & live trim
        io.command()
        cli('set', f'{base}:{P_MIN_PULSE_US}={args.min_us}', code=5)  # locked_while_armed

        for cmd, exp_pos in (
            (0.0, 0.0),
            (SOFT_MIN_ANGLE, SOFT_MIN_ANGLE),
            (SOFT_MAX_ANGLE, SOFT_MAX_ANGLE),
            (1.5, SOFT_MAX_ANGLE),
            (-1.5, SOFT_MIN_ANGLE),
            (0.0, 0.0),
        ):
            exp_us = expected_pulse_us(exp_pos, args.min_us, args.max_us)
            f = io.wait_sample(
                lambda fr, ep=exp_pos, eu=exp_us: (
                    fr['typed_values'][3] is True
                    and fr['typed_values'][4] is False
                    and fr['typed_values'][0] is not None
                    and abs(fr['typed_values'][0] - ep) < 1e-4
                    and abs(fr['typed_values'][1] - ep) < 1e-4
                    and abs(fr['typed_values'][2] - eu) < 1.0
                ),
                command_values=[cmd],
            )
            assert f['typed_values'][3] is True

        # Live trim shifts pulse width while staying clamped to [min_us, max_us].
        io.command([0.0])
        cli('set', f'{base}:{P_TRIM}=0.25')
        exp_trim_us = expected_pulse_us(0.0, args.min_us, args.max_us, trim=0.25)
        f = io.wait_sample(
            lambda fr: fr['typed_values'][3] is True and abs(fr['typed_values'][2] - exp_trim_us) < 1.0,
            keepalive=True,
        )
        assert abs(f['typed_values'][1]) < 1e-4, f

        io.command([SOFT_MAX_ANGLE])
        cli('set', f'{base}:{P_TRIM}=0.5')
        f = io.wait_sample(
            lambda fr: fr['typed_values'][3] is True and abs(fr['typed_values'][2] - args.max_us) < 1.0,
            command_values=[SOFT_MAX_ANGLE],
        )
        assert f['typed_values'][2] <= args.max_us + 1e-3, f

        io.command([SOFT_MIN_ANGLE])
        cli('set', f'{base}:{P_TRIM}=-0.5')
        f = io.wait_sample(
            lambda fr: fr['typed_values'][3] is True and abs(fr['typed_values'][2] - args.min_us) < 1.0,
            command_values=[SOFT_MIN_ANGLE],
        )
        assert f['typed_values'][2] >= args.min_us - 1e-3, f

        io.command([0.0])
        cli('set', f'{base}:{P_TRIM}=0')
        io.wait_sample(
            lambda fr: abs(fr['typed_values'][2] - expected_pulse_us(0.0, args.min_us, args.max_us)) < 1.0,
            command_values=[0.0],
        )
        print('PASS commanding, calibration, soft limits and live trim clamping', flush=True)

        # 5. Slew-rate limiting (max_speed > 0)
        io.wait_sample(
            lambda fr: fr['typed_values'][1] is not None and abs(fr['typed_values'][1] - (-0.8)) < 1e-4,
            command_values=[-0.8],
        )
        io.command([-0.8])
        cli('set', f'{base}:{P_MAX_SPEED}=0.8')
        slew_positions = []
        deadline = time.monotonic() + 5.0
        while time.monotonic() < deadline:
            io.command([0.8])
            fr = io.sample_frame()
            pos = fr['typed_values'][1]
            assert pos is not None and math.isfinite(pos), fr
            slew_positions.append(pos)
            if abs(pos - 0.8) < 1e-3:
                break
            time.sleep(.02)
        assert abs(slew_positions[-1] - 0.8) < 1e-3, ('slew did not converge', slew_positions[-5:])
        assert all(b >= a - 1e-4 for a, b in zip(slew_positions, slew_positions[1:])), (
            'slew not monotonic', slew_positions)
        assert any(-0.75 < p < 0.75 for p in slew_positions), (
            'expected intermediate slew samples', slew_positions)
        io.command([0.8])
        cli('set', f'{base}:{P_MAX_SPEED}=0')
        print(f'PASS slew-rate limiting ({len(slew_positions)} monotonic samples converging to 0.8 rad)',
              flush=True)

        # 6. Actions: release & park (armed) and NotArmed refusal (disarmed)
        io.command()
        cli('action', f'{base}:{A_RELEASE}')
        f = io.wait_sample(lambda fr: fr['typed_values'][3] is False and fr['typed_values'][4] is True,
                           keepalive=True)
        assert f['typed_values'][2] == 0.0 and f['typed_values'][1] == 0.0, f

        io.command()
        cli('action', f'{base}:{A_PARK}')
        park_us = expected_pulse_us(0.0, args.min_us, args.max_us)
        f = io.wait_sample(
            lambda fr: (
                fr['typed_values'][3] is True
                and fr['typed_values'][4] is False
                and fr['typed_values'][1] is not None
                and abs(fr['typed_values'][1]) < 1e-4
                and abs(fr['typed_values'][2] - park_us) < 1.0
            ),
            keepalive=True,
        )
        assert abs(f['typed_values'][0]) < 1e-4, f

        cli('disarm')
        for act_id in (A_RELEASE, A_PARK):
            refused = cli('action', f'{base}:{act_id}', code=5)
            assert refused['result'] == 7, ('expected Result::NotArmed', act_id, refused)
        print('PASS actions: release/park while armed and NotArmed while disarmed', flush=True)

        # 7. testgen handoff on position_sp (verified deterministically via capture)
        target_ref = f'{base}:{I_POSITION_SP}'
        samples = args.loop_rate * 2
        pre = max(2, args.loop_rate // 4)
        cli('capture-config', 0, 1, samples, pre, 'testgen_start',
            target_ref, f'{base}:{S_APPLIED_POSITION}', f'{base}:{S_OUTPUT_ACTIVE}')
        cli('capture-arm')
        deadline = time.monotonic() + 10.0
        while cli('capture-status')['recorded'] < pre:
            assert time.monotonic() < deadline, 'pre-trigger capture did not fill'
            time.sleep(.05)
        run_res = cli('testgen-run', 0, 20, 8000, 0, target_ref, 'step', 0.0, 0.5, 0, 0, 800, 1)
        assert run_res['status']['reason'] == 'completed' and not run_res['interrupted'], run_res
        done = cli('capture-wait', 10000)['status']
        rows = [r['typed_values'] for r in cli('capture-read')['rows']]
        trig = done['trigger_index']
        assert trig is not None and trig <= pre, done
        active_rows = rows[trig:trig + max(2, int(args.loop_rate * 0.6))]
        assert any(r[2] is True and r[1] is not None and abs(r[1] - 0.5) < 1e-4 for r in active_rows), (
            'servo did not follow testgen step', active_rows[:5])
        cli('capture-abort')
        f = io.wait_sample(lambda fr: fr['typed_values'][3] is False)
        assert f['typed_values'][2] == 0.0, f
        print('PASS testgen step handoff and clean disarm stop', flush=True)

        # 8. Watchdog expiry in stop_pwm, then hold_park + smooth slew + watchdog return to park
        cli('arm')
        io.wait_sample(
            lambda fr: fr['typed_values'][3] is True and fr['typed_values'][1] is not None
            and abs(fr['typed_values'][1] - 0.4) < 1e-4,
            command_values=[0.4],
        )
        io.wait_watchdog()
        f = io.wait_sample(lambda fr: fr['typed_values'][3] is False and fr['typed_values'][2] == 0.0)
        assert f['typed_values'][1] == 0.0, f

        park_angle = -0.5
        park_us = expected_pulse_us(park_angle, args.min_us, args.max_us)
        cli('set',
            f'{base}:{P_PARK_POSITION}={park_angle}',
            f'{base}:{P_DISARM_MODE}=1',
            f'{base}:{P_MAX_SPEED}=0.6')
        f = io.wait_sample(
            lambda fr: (
                fr['typed_values'][3] is True
                and fr['typed_values'][4] is False
                and fr['typed_values'][1] is not None
                and abs(fr['typed_values'][1] - park_angle) < 1e-4
                and abs(fr['typed_values'][2] - park_us) < 1.0
            )
        )
        assert abs(f['typed_values'][0] - park_angle) < 1e-4, f

        # ARM in hold_park: retains park output while waiting_for_command, then slews smoothly.
        cli('arm')
        f = io.wait_sample(
            lambda fr: (
                fr['typed_values'][3] is True
                and fr['typed_values'][4] is True
                and fr['typed_values'][1] is not None
                and abs(fr['typed_values'][1] - park_angle) < 1e-4
            ),
            keepalive=True,
        )
        hp_positions = []
        deadline = time.monotonic() + 5.0
        while time.monotonic() < deadline:
            io.command([0.5])
            fr = io.sample_frame()
            pos = fr['typed_values'][1]
            assert pos is not None and math.isfinite(pos), fr
            hp_positions.append(pos)
            if abs(pos - 0.5) < 1e-3:
                break
            time.sleep(.02)
        assert abs(hp_positions[-1] - 0.5) < 1e-3, ('hold_park slew did not converge', hp_positions[-5:])
        assert all(b >= a - 1e-4 for a, b in zip(hp_positions, hp_positions[1:])), (
            'hold_park slew not monotonic', hp_positions)
        assert any(-0.45 < p < 0.45 for p in hp_positions), (
            'expected smooth slew out of hold_park', hp_positions)

        # Watchdog expiry in hold_park returns output to park_position.
        io.wait_watchdog()
        f = io.wait_sample(
            lambda fr: (
                fr['typed_values'][3] is True
                and fr['typed_values'][4] is False
                and fr['typed_values'][1] is not None
                and abs(fr['typed_values'][1] - park_angle) < 1e-4
                and abs(fr['typed_values'][2] - park_us) < 1.0
            )
        )
        assert abs(f['typed_values'][0] - park_angle) < 1e-4, f
        print('PASS watchdog stop_pwm and hold_park (smooth slew + watchdog return to park)', flush=True)

        # 9. ConfigInvalid interlock (even while in hold_park)
        cli('set', f'{base}:{P_MIN_PULSE_US}={args.max_us}', f'{base}:{P_MAX_PULSE_US}={args.min_us}')
        wait_diag_active(cli, 3, inst, True)
        f = io.wait_sample(lambda fr: fr['typed_values'][3] is False and fr['typed_values'][2] == 0.0)
        assert f['typed_values'][1] == 0.0, f
        refused = cli('arm', code=5)
        assert refused['detail'] == 39, ('expected ArmBlocked while ConfigInvalid', refused)

        cli('set', f'{base}:{P_MIN_PULSE_US}={args.min_us}', f'{base}:{P_MAX_PULSE_US}={args.max_us}')
        wait_diag_active(cli, 3, inst, False)
        io.wait_sample(
            lambda fr: fr['typed_values'][3] is True
            and fr['typed_values'][1] is not None
            and abs(fr['typed_values'][1] - park_angle) < 1e-4
        )
        cli('arm')
        cli('disarm')
        print('PASS ConfigInvalid interlock: forces low in hold_park, blocks ARM, clears when valid',
              flush=True)

        stats = io.sample_frame()['typed_values']
        max_run_us, overruns = stats[5], stats[6]
        if args.modules == 'real':
            assert overruns == 0, ('control loop overruns on real board', max_run_us, overruns)
        print(f'control loop at {args.loop_rate} Hz: longest tick {max_run_us} us, {overruns} overruns',
              flush=True)

        if args.stack_wait:
            time.sleep(args.stack_wait)
    finally:
        cli('disarm')
        cli('capture-abort')
        restore(cli, created, original, refs, settings)


def run_pool_check(cli, args):
    """Verify ESP32-S3 LEDC pool limits: 8 channels max, 4 distinct frequency timers max."""
    # A: 8 channels at shared 50 Hz succeed; 9th fails with InitFailed and blocks ARM.
    info, original, refs, settings = preflight(cli)
    created = []
    try:
        assert len(POOL_PINS) >= 9, POOL_PINS
        for n in range(9):
            inst = cli('add', SERVO, f'srv_ch{n}', 0)['instance']
            created.append((SERVO, inst))
            cli('set', f'{SERVO}:{inst}:{P_PWM_PIN}={POOL_PINS[n]}',
                f'{SERVO}:{inst}:{P_PWM_FREQ_HZ}=50')
        set_rates(cli, info, args.loop_rate)
        cli.reboot()
        recs = [x for x in cli('instances') if x['type'] == SERVO]
        states = [x['state'] for x in recs]
        assert sorted(states) == [0] * 8 + [1], ('expected 8 ok + 1 failed channel', recs)
        failed_inst = next(x['instance'] for x in recs if x['state'] == 1)
        init_entry = find_diag(cli, 1, failed_inst)
        assert init_entry is not None and (init_entry['state'] & 1), (
            'expected InitFailed for 9th channel', failed_inst, cli('diag-entries'))
        cli('cmd-config', 0, 0)
        refused = cli('arm', code=5)
        assert refused['result'] == 9 and refused['detail'] == 32, refused
        overruns = loop0_overruns(cli('status'))
        if args.modules == 'real':
            assert overruns == 0, ('pool channel check overruns', overruns)
        print(f'PASS pool channel limit: 8 servos started on 1 timer, 9th failed (InitFailed) and ARM refused ({overruns} overruns)',
              flush=True)
    finally:
        restore(cli, created, original, refs, settings)

    # B: 4 distinct frequencies succeed; 5th distinct frequency fails with InitFailed.
    info, original, refs, settings = preflight(cli)
    created = []
    try:
        for n, freq in enumerate(POOL_FREQS):
            inst = cli('add', SERVO, f'srv_frq{n}', 0)['instance']
            created.append((SERVO, inst))
            cli('set', f'{SERVO}:{inst}:{P_PWM_PIN}={POOL_PINS[n]}',
                f'{SERVO}:{inst}:{P_PWM_FREQ_HZ}={freq}')
        set_rates(cli, info, args.loop_rate)
        cli.reboot()
        recs = [x for x in cli('instances') if x['type'] == SERVO]
        states = [x['state'] for x in recs]
        assert sorted(states) == [0] * 4 + [1], ('expected 4 ok + 1 failed frequency timer', recs)
        failed_inst = next(x['instance'] for x in recs if x['state'] == 1)
        init_entry = find_diag(cli, 1, failed_inst)
        assert init_entry is not None and (init_entry['state'] & 1), (
            'expected InitFailed for 5th distinct frequency', failed_inst, cli('diag-entries'))
        cli('cmd-config', 0, 0)
        refused = cli('arm', code=5)
        assert refused['result'] == 9 and refused['detail'] == 32, refused
        overruns = loop0_overruns(cli('status'))
        if args.modules == 'real':
            assert overruns == 0, ('pool timer check overruns', overruns)
        print(f'PASS pool timer limit: 4 distinct frequencies started, 5th failed (InitFailed) and ARM refused ({overruns} overruns)',
              flush=True)
    finally:
        restore(cli, created, original, refs, settings)


def run(cli_path, endpoint, args):
    cli = Device(cli_path, endpoint)
    info = cli.connect()
    if args.modules == 'real' and info['firmware_version'].endswith('-vdev'):
        sys.exit('servo_smoke.py: error: --modules real refused on vdev; no configuration was changed')
    trace = []
    run_functional(cli, args, trace)
    if args.pool_check:
        run_pool_check(cli, args)
    if args.report:
        Path(args.report).write_text(
            json.dumps({'pass': True, 'endpoint': endpoint, 'trace': trace}, indent=2),
            encoding='utf-8',
        )


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--cli', required=True)
    ap.add_argument('--endpoint', help='device endpoint (tcp://... or serial://...)')
    ap.add_argument('--vdev', help='spawn an isolated drivelink-vdev binary for this run')
    ap.add_argument('--modules', choices=['vdev', 'real'], default='vdev')
    ap.add_argument('--no-servo', action='store_true',
                    help='with --modules real: bare bench board without a physical servo attached')
    ap.add_argument('--confirm-first-run', action='store_true',
                    help='with --modules real (servo attached): confirm safe travel limits and clear path')
    ap.add_argument('--pwm-pin', type=int, default=None, help='servo PWM GPIO pin (default 4 on vdev)')
    ap.add_argument('--pwm-freq', type=int, default=50, help='LEDC PWM frequency in Hz (50..333, default 50)')
    ap.add_argument('--min-us', type=int, default=1000, help='minimum pulse width in us (300..2700, default 1000)')
    ap.add_argument('--max-us', type=int, default=2000, help='maximum pulse width in us (300..2700, default 2000)')
    ap.add_argument('--loop-rate', type=int, default=None,
                    help='control loop rate in Hz (default 50 on vdev, 1000 on real)')
    ap.add_argument('--pool-check', action='store_true',
                    help='also verify 8-channel and 4-frequency-timer LEDC pool exhaustion')
    ap.add_argument('--report', help='write JSON sample trace report to PATH')
    ap.add_argument('--stack-wait', type=float, default=0,
                    help='hold configured layout for N seconds for console stack observation')
    args = ap.parse_args()

    if bool(args.endpoint) == bool(args.vdev):
        ap.error('supply exactly one of --endpoint or --vdev')
    if not 50 <= args.pwm_freq <= 333:
        ap.error('--pwm-freq must be 50..333 Hz')
    if not (300 <= args.min_us < args.max_us <= 2700):
        ap.error('need 300 <= --min-us < --max-us <= 2700')
    if args.max_us * args.pwm_freq >= 1_000_000:
        ap.error('--max-us must be strictly less than PWM period (1_000_000 / --pwm-freq)')
    if args.loop_rate is None:
        args.loop_rate = 1000 if args.modules == 'real' else 50
    if not 10 <= args.loop_rate <= 2000:
        ap.error('--loop-rate must be 10..2000 Hz')
    if not math.isfinite(args.stack_wait) or not 0 <= args.stack_wait <= 3600:
        ap.error('--stack-wait must be 0..3600 s')

    if args.modules == 'real':
        if args.vdev or not args.endpoint.startswith('serial://'):
            ap.error('--modules real requires a serial:// endpoint; no configuration was changed')
        if args.pwm_pin is None:
            ap.error('--modules real requires --pwm-pin')
        if args.pool_check and not args.no_servo:
            ap.error('--pool-check on real hardware is a bare-board check: add --no-servo')
        if not args.no_servo and not args.confirm_first_run:
            ap.error('driving a real servo requires --confirm-first-run (or --no-servo on a bare board)')
    else:
        if args.pwm_pin is None:
            args.pwm_pin = 4

    if args.vdev:
        with tempfile.TemporaryDirectory(prefix='drivelink-servo-') as state:
            proc = subprocess.Popen(
                [args.vdev, '--port', '0', '--state', state],
                stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True,
            )
            try:
                ready = proc.stdout.readline().strip()
                assert ready.startswith('READY '), (ready, proc.stderr.read())
                run(args.cli, ready[6:], args)
            finally:
                proc.kill()
                proc.communicate(timeout=10)
    else:
        run(args.cli, args.endpoint, args)


if __name__ == '__main__':
    try:
        main()
    except (AssertionError, RuntimeError) as exc:
        sys.exit(f'servo_smoke.py: {exc}')
