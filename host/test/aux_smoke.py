"""End-to-end smoke test for the aux raw-I/O types on drivelink-vdev.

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
NAMES = {BUS_SIM: 'bus.sim', LINK: 'link.aux', MOTOR: 'actuator.aux_pwm_dir',
         ENCODER: 'feedback.aux_quadrature', SERVO: 'actuator.aux_servo_pwm'}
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
        cli('set', f'{PID}:{pid}:32=0.12', f'{PID}:{pid}:33=0.8', f'{PID}:{pid}:17=0.6', f'{PID}:{pid}:18=8')
        cli.reboot()
        states = {(r['type'], r['instance']): r['state'] for r in cli('instances')}
        assert all(states[c] == 0 for c in created), ('every aux instance runs', states)
        link_ref = f'{LINK}:{link}'
        p = f'{PID}:{pid}'
        # Samples: encoder count, velocity, motor applied duty, servo pulse,
        # link state, link reset count.
        io = Groups(cli, [f'{p}:514', f'{p}:512', f'{p}:513', f'{SERVO}:{servo}:512'],
                    [f'{ENCODER}:{encoder}:258', f'{ENCODER}:{encoder}:256', f'{MOTOR}:{motor}:256',
                     f'{SERVO}:{servo}:258', f'{link_ref}:{LINK_STATE}', f'{link_ref}:{LINK_RESETS}'],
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
        tail = [s[1] for s in velocity[-5:]]
        assert abs(sum(tail) / len(tail) - 2) < .4, ('a velocity loop through the aux', velocity[-5:])
        print('PASS open loop, velocity loop and servo through the aux', flush=True)

        # The aux vanishes while armed.
        cli('set', f'{BUS_SIM}:{bus}:{BUS_PRESENT_MASK}=0')
        status = wait(lambda: (lambda s: s if s['arm_state'] != 1 else None)(cli('status')), 'LinkLost to disarm')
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
            finally:
                proc.kill()
                proc.communicate(timeout=10)
    else:
        run(args.cli, args.endpoint, args.loop_rate)


if __name__ == '__main__':
    try:
        main()
    except (AssertionError, RuntimeError) as exc:
        sys.exit(f'aux_smoke.py: {exc}')
