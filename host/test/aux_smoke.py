"""End-to-end smoke test for raw-I/O and closed-loop aux types on drivelink-vdev.

vdev registers bus.sim, link.aux and the aux types, and its plant moves each
simulated aux's k-th encoder with its k-th motor (host/vdev/README.md). This
adds, on loop 0, a bus.sim, a link.aux node on it, actuator.aux_pwm_dir,
feedback.aux_quadrature and actuator.aux_servo_pwm on the node, and a
controller.cascade_pid on the aux motor and encoder, then checks:

- discovery: the aux types by name, their `node` ref and ConfigRejected;
- the link reaches cyclic after a save and reboot, and LinkDown clears;
- open loop and a velocity loop through the aux (the encoder follows the
  motor), and the servo's pulse;
- the aux vanishing while armed (present_mask 0): LinkLost disarms and
  LinkDown blocks ARM; it coming back brings the link and ARM back.

vdev only: it needs bus.sim. Requires a clean loops-only layout with idle
groups and restores the original saved layout and settings on exit.
"""
import argparse
import math
import subprocess
import sys
import tempfile
import time

from motor_smoke import Device, Groups, preflight, restore, set_rates

PID, BUS_SIM, LINK, MOTOR, ENCODER, SERVO = 0x20, 0x42, 0x48, 0x24, 0x25, 0x26
AUX_PID = 0x27
NAMES = {BUS_SIM: 'bus.sim', LINK: 'link.aux', MOTOR: 'actuator.aux_pwm_dir',
         ENCODER: 'feedback.aux_quadrature', SERVO: 'actuator.aux_servo_pwm',
         AUX_PID: 'controller.aux_cascade_pid'}
LINK_STATE, LINK_RESETS = 256, 267  # link.aux signals
LINK_DOWN, LINK_LOST = 2, 3       # link.aux diag codes
BUS_PRESENT_MASK = 2              # bus.sim param
BLOCKS_ARM = 39                   # result detail
CYCLIC = 3                        # link.aux state


def wiring(type_, instance):
    return (type_ << 8) | instance


def check_discovery(cli):
    types = {t['type']: t for t in cli('types')}
    for type_, name in NAMES.items():
        assert type_ in types and types[type_]['name'] == name, (type_, types.get(type_))
    for type_, node_id in ((MOTOR, 6), (ENCODER, 9), (SERVO, 14)):
        items = {i['name']: i for i in cli('items', type_)}
        assert items['node']['id'] == node_id and items['node']['kind'] == 0, items['node']
        assert not items['pwm_pin' if type_ != ENCODER else 'pin_a']['flags'] & 0x20, 'aux pins are not GPIO'
    codes = {(c['source'], c['code']): c['name'] for c in cli('codes')}
    for type_, code in ((MOTOR, 3), (ENCODER, 3), (SERVO, 4)):
        assert codes.get((type_, code)) == 'ConfigRejected', (type_, code)
    assert codes.get((LINK, LINK_DOWN)) == 'LinkDown' and codes.get((LINK, LINK_LOST)) == 'LinkLost'
    print('PASS aux discovery: types, node refs, plain aux pins, ConfigRejected', flush=True)


def diag_active(cli, source, code, instance):
    for entry in cli('diag-entries'):
        if entry['source'] == source and entry['code'] == code and entry['instance'] == instance:
            return bool(entry['state'] & 2)
    return False


def wait(predicate, what, timeout=5.0):
    deadline = time.monotonic() + timeout
    while True:
        value = predicate()
        if value:
            return value
        if time.monotonic() >= deadline:
            raise AssertionError(('timed out waiting for', what))
        time.sleep(.05)


def run(cli_path, endpoint, loop_rate):
    cli = Device(cli_path, endpoint)
    info, original, refs, settings = preflight(cli)
    assert info['firmware_version'].endswith('-vdev'), 'aux_smoke.py runs on vdev only (bus.sim)'
    created, trace = [], []
    try:
        check_discovery(cli)
        for type_, label in ((BUS_SIM, 'aux_bus'), (LINK, 'aux0'), (MOTOR, 'aux_motor'),
                             (ENCODER, 'aux_enc'), (SERVO, 'aux_servo'), (PID, 'aux_pid')):
            created.append((type_, cli('add', type_, label, 0)['instance']))
        bus, link, motor, encoder, servo, pid = (i for _, i in created)
        node = wiring(LINK, link)
        cli('set', f'{LINK}:{link}:1={wiring(BUS_SIM, bus)}', f'{LINK}:{link}:2=0', f'{LINK}:{link}:4=500',
            f'{MOTOR}:{motor}:6={node}', f'{MOTOR}:{motor}:1=1', f'{MOTOR}:{motor}:2=2',
            f'{ENCODER}:{encoder}:9={node}', f'{ENCODER}:{encoder}:1=3', f'{ENCODER}:{encoder}:2=4',
            f'{SERVO}:{servo}:14={node}', f'{SERVO}:{servo}:1=5',
            f'{PID}:{pid}:1={wiring(MOTOR, motor)}', f'{PID}:{pid}:2={wiring(ENCODER, encoder)}')
        set_rates(cli, info, loop_rate)
        # The desktop plant publishes counts on its own thread. Filter the
        # count bursts before the PID turns that scheduling jitter into reversals.
        cli('set', f'{ENCODER}:{encoder}:6=5', f'{PID}:{pid}:32=0.12', f'{PID}:{pid}:33=0.8',
            f'{PID}:{pid}:17=0.6', f'{PID}:{pid}:18=8')
        cli.reboot()
        states = {(r['type'], r['instance']): r['state'] for r in cli('instances')}
        assert all(states[c] == 0 for c in created), ('every aux instance runs', states)
        link_ref = f'{LINK}:{link}'
        p = f'{PID}:{pid}'
        # Samples: encoder count, velocity, motor applied duty, servo pulse,
        # link state, resets, requested duty, force, loop ticks and overruns.
        io = Groups(cli, [f'{p}:514', f'{p}:512', f'{p}:513', f'{SERVO}:{servo}:512'],
                    [f'{ENCODER}:{encoder}:258', f'{ENCODER}:{encoder}:256', f'{MOTOR}:{motor}:256',
                     f'{SERVO}:{servo}:258', f'{link_ref}:{LINK_STATE}', f'{link_ref}:{LINK_RESETS}',
                     f'{p}:258', f'{MOTOR}:{motor}:257', '5:0:256', '5:0:257'],
                    loop_rate, trace)
        wait(lambda: io.sample()[4] == CYCLIC, 'a cyclic link')
        wait(lambda: not diag_active(cli, LINK, LINK_DOWN, link), 'LinkDown to clear')
        print('PASS aux layout saved, rebooted and the link cyclic', flush=True)

        cli('arm')
        start = io.sample()[0]
        samples = io.drive([.3, 0, 0, .5], 1.5)
        assert samples[-1][0] > start + 200, ('the aux encoder follows the aux motor', start, samples[-3:])
        assert abs(samples[-1][2] - .3) < 1e-4, samples[-1]
        pulse = 1500 + .5 / (math.pi / 2) * 500
        assert abs(samples[-1][3] - pulse) < 1.5, ('the servo pulse', samples[-1])
        io.command()
        cli('set', f'{p}:16=1')  # velocity mode
        velocity = io.drive([0, 2, 0, .5], 4)
        tail = velocity[-5:]
        assert tail and abs(sum(s[1] for s in tail) / len(tail) - 2) < .4, (
            'a velocity loop through the aux', tail, cli('diag-entries'))
        assert all(s[4] == CYCLIC and not s[7] for s in tail), ('raw motor stays released on a cyclic link', tail)
        print('PASS open loop, velocity loop and servo through the aux', flush=True)

        # The aux vanishes while armed.
        cli('set', f'{BUS_SIM}:{bus}:{BUS_PRESENT_MASK}=0')
        def link_disarmed():
            # Keep the command watchdog fed while waiting for the aux link's
            # own fault. A prefix cannot refresh the motor setpoint.
            io.command()
            status = cli('status')
            return status if status['arm_state'] != 1 else None

        status = wait(link_disarmed, 'LinkLost to disarm')
        assert status['arm_state'] == 2, ('a disarming fault', status)
        wait(lambda: diag_active(cli, LINK, LINK_DOWN, link), 'LinkDown')
        wait(lambda: not diag_active(cli, LINK, LINK_LOST, link), 'LinkLost to clear after disarm')
        cli('ack-fault')
        assert cli('arm', code=5)['detail'] == BLOCKS_ARM
        cli('set', f'{BUS_SIM}:{bus}:{BUS_PRESENT_MASK}=65535')
        wait(lambda: io.sample()[4] == CYCLIC, 'the link back')
        wait(lambda: not diag_active(cli, LINK, LINK_DOWN, link), 'LinkDown to clear again')
        assert io.sample()[5] >= 1, 'the aux reset is counted'
        io.command()
        cli('arm')
        io.drive([.2, 0, 0, 0], .3)
        cli('disarm')
        print('PASS aux gone: LinkLost disarmed, LinkDown blocked ARM; back: cyclic and ARM again', flush=True)
    finally:
        restore(cli, created, original, refs, settings)


def run_closed_loop(cli_path, endpoint, loop_rate):
    cli = Device(cli_path, endpoint)
    info, original, refs, settings = preflight(cli)
    assert info['firmware_version'].endswith('-vdev')
    created = []
    try:
        for type_, label in ((BUS_SIM, 'closed_bus'), (LINK, 'closed_aux'), (AUX_PID, 'closed_pid')):
            created.append((type_, cli('add', type_, label, 0)['instance']))
        bus, node, pid = (i for _, i in created)
        p = f'{AUX_PID}:{pid}'
        items = {i['name']: i['id'] for i in cli('items', AUX_PID)}

        def ref(name):
            return f'{p}:{items[name]}'

        cli('set', f'{BUS_SIM}:{bus}:1=i2c', f'{LINK}:{node}:1={wiring(BUS_SIM, bus)}',
            f'{LINK}:{node}:2=8', f'{LINK}:{node}:4=500', f'{ref("node")}={wiring(LINK, node)}',
            f'{ref("pwm_pin")}=1', f'{ref("dir_pin")}=2', f'{ref("pin_a")}=3', f'{ref("pin_b")}=4')
        # The filter rejects the desktop plant thread's scheduling jitter.
        cli('set', f'{ref("vel.kp")}=0.12', f'{ref("vel.ki")}=0.8', f'{ref("velocity_cutoff")}=5',
            f'{ref("mode")}=velocity')
        set_rates(cli, info, loop_rate)
        cli.reboot()
        ready = lambda: cli('action', ref('params_ready'))['values'][0] == 1
        wait(ready, 'initial closed-loop parameters to apply')
        io = Groups(cli, [ref('velocity_sp')], [ref('position'), ref('velocity'), ref('params_pending')],
                    loop_rate, [])
        cli('arm')
        samples = io.drive([2], 4)
        tail = samples[-20:]
        assert tail and abs(sum(s[1] for s in tail) / len(tail) - 2) < .4, tail
        assert samples[-1][0] > samples[0][0] + 1, samples[-1]
        cli('disarm')

        # Testgen times out on an absent aux, then waits through its new
        # session and gain acknowledgement once the aux comes back.
        mask = f'{BUS_SIM}:{bus}:{BUS_PRESENT_MASK}'
        cli('set', f'{mask}=0')
        wait(lambda: not ready(), 'aux to disappear')
        cli('set', f'{ref("vel.kp")}=0.2')
        target = ref('velocity_sp')
        cli('testgen-start', 0, target, 'step', 0, 1, 0, 0, 600, 1, code=4)
        assert cli('testgen-status', 0)['state'] == 'idle'
        assert cli('status')['arm_state'] == 0
        cli('set', f'{mask}=65535')
        assert not ready(), 'testgen should be started while the aux is negotiating'
        result = cli('testgen-run', 0, 20, 5000, 0, target, 'step', 0, 1, 0, 0, 600, 1)
        assert result['status']['reason'] == 'completed', result
        assert cli('status')['arm_state'] == 0
        print('PASS closed-loop I2C plant, testgen timeout, and testgen after gain acknowledgement', flush=True)
    finally:
        restore(cli, created, original, refs, settings)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--cli', required=True)
    ap.add_argument('--endpoint', help='a running vdev (tcp://...)')
    ap.add_argument('--vdev', help='spawn an isolated drivelink-vdev binary for this run')
    ap.add_argument('--loop-rate', type=int, default=50, help='loop 0 rate in Hz (default 50)')
    args = ap.parse_args()
    if bool(args.endpoint) == bool(args.vdev):
        ap.error('supply exactly one of --endpoint or --vdev')
    if args.vdev:
        with tempfile.TemporaryDirectory(prefix='drivelink-aux-') as state:
            proc = subprocess.Popen([args.vdev, '--port', '0', '--state', state],
                                    stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
            try:
                ready = proc.stdout.readline().strip()
                assert ready.startswith('READY '), (ready, proc.stderr.read())
                run(args.cli, ready[6:], args.loop_rate)
                run_closed_loop(args.cli, ready[6:], args.loop_rate)
            finally:
                proc.kill()
                proc.communicate(timeout=10)
    else:
        run(args.cli, args.endpoint, args.loop_rate)
        run_closed_loop(args.cli, args.endpoint, args.loop_rate)


if __name__ == '__main__':
    try:
        main()
    except (AssertionError, RuntimeError) as exc:
        sys.exit(f'aux_smoke.py: {exc}')
