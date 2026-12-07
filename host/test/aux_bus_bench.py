"""Bare-board smoke for the ESP32-S3 aux masters, with no aux connected."""

import argparse
import json
from pathlib import Path
import sys

from aux_smoke import BLOCKS_ARM, LINK, LINK_DOWN, SERVO, diag_active, wait, wiring
from bench import Device, is_serial, is_vdev
from bench.layout import (RECOVERY_SCRIPT, SAFE_MODE, Snapshot, preflight, recovery_instruction,
                          restore as restore_layout, save_recovery)


SPI, I2C = 0x40, 0x41
OVERLOADED, BUS_FAULT = 2, 3
DIAG_ACTIVE = 2
ARM_INTERLOCK_FLAGS = 2 | 4
LAYOUTS = (
    (SPI, 'spi', True, 500, 0, dict(sclk=12, mosi=11, miso=13, cs0=10, boot0=14, clock_hz=1_000_000)),
    (I2C, 'i2c', False, 100, 0x08, dict(sda=4, scl=5, boot0=15, port=0, clock_hz=400_000)),
)


def devices(layout):
    type_id, name = layout[:2]
    return ((type_id, f'ab_{name}_bus'), (LINK, f'ab_{name}_node'), (SERVO, f'ab_{name}_servo'))


def assignments(cli, type_id, instance, **params):
    ids = {item['name']: item['id'] for item in cli('items', type_id)}
    return [f'{type_id}:{instance}:{ids[name]}={value}' for name, value in params.items()]


def configure(cli, layout, loop):
    type_id, _, _, rate, node_id, params = layout
    instances = [(module, cli('add', module, label, loop)['instance']) for module, label in devices(layout)]
    bus, node, servo = (instance for _, instance in instances)
    config = [*assignments(cli, type_id, bus, **params),
              *assignments(cli, LINK, node, bus=wiring(type_id, bus), node_id=node_id),
              *assignments(cli, SERVO, servo, node=wiring(LINK, node), pwm_pin=1)]
    cli('set', *config)
    # SET batches cannot mix pending module parameters and live loop settings.
    rate_config = f'5:{loop}:1={rate}'
    cli('set', rate_config)
    return instances, bus, node, [*config, rate_config]


def arm_blockers(cli):
    interlocks = {(code['source'], code['code']) for code in cli('codes')
                  if code['flags'] & ARM_INTERLOCK_FLAGS}
    return {(entry['source'], entry['code'], entry['instance']) for entry in cli('diag-entries')
            if entry['state'] & DIAG_ACTIVE and (entry['source'], entry['code']) in interlocks}


def check(cli, layout, loop, group, bus, node):
    type_id, name, _, rate, _, _ = layout
    def budget(active):
        return diag_active(cli, type_id, OVERLOADED, bus) == active
    wait(lambda: diag_active(cli, LINK, LINK_DOWN, node), f'{name} LinkDown')
    wait(lambda: budget(False), f'{name} initial budget')
    assert not diag_active(cli, type_id, BUS_FAULT, bus), f'{name} BusFault on bare board'

    # The deliberately slow SPI clock and the packed I2C exchange both
    # exceed half of a 500 us period, even before module execution time.
    cli('set', f'5:{loop}:1=2000')
    wait(lambda: budget(True), f'{name} BusOverloaded')
    cli('set', f'5:{loop}:1={rate}')
    wait(lambda: budget(False), f'{name} BusOverloaded to clear')
    blockers = arm_blockers(cli)
    assert blockers == {(LINK, LINK_DOWN, node)}, (name, 'expected LinkDown as sole ARM blocker', blockers)
    assert cli('arm', code=5)['detail'] == BLOCKS_ARM
    assert cli('status')['arm_state'] == 0

    cli('sub-config', group, loop, max(1, rate // 20), *(f'5:{loop}:{key}' for key in (256, 257, 258, 259)))
    first = cli('sub-stream', group)['typed_values']
    last = cli('sub-stream', group)['typed_values']
    assert last[0] > first[0], (name, first, last)
    print(f'PASS {name}: starts, LinkDown blocks ARM, overload raises and clears', flush=True)
    print(f'{name} loop stats (ticks, overruns, last/max us): {last}', flush=True)
    return last


def run(cli, report, recovery_file, *, observe_stacks=None):
    info, snapshot = preflight(cli)
    assert not is_vdev(info), 'requires device firmware'
    assert cli('status')['arm_state'] == 0, 'requires an initially disarmed board'
    types = {item['type']: item['name'] for item in cli('types')}
    assert all(types.get(type_id) == name for type_id, name in
               ((SPI, 'bus.spi'), (I2C, 'bus.i2c'), (LINK, 'link.aux'), (SERVO, 'actuator.aux_servo_pwm')))
    loops = {realtime: next((loop['id'] for loop in info['loops'] if loop['realtime'] == realtime), None)
             for realtime in (True, False)}
    assert None not in loops.values(), 'requires a real-time loop and a non-real-time loop'
    snapshot.temporary = [device for layout in LAYOUTS for device in devices(layout)]
    try:
        save_recovery(recovery_file, snapshot)
    except FileExistsError:
        print(recovery_instruction(RECOVERY_SCRIPT, cli, recovery_file), file=sys.stderr, flush=True)
        raise
    evidence, stacks = {}, {}
    for layout in LAYOUTS:
        loop = loops[layout[2]]
        try:
            created, bus, node, config = configure(cli, layout, loop)
            expected_refs = [item.split('=', 1)[0] for item in config]
            expected_values = cli('get-pending', *expected_refs)['typed_values']
            cli.reboot()
            states = {(row['type'], row['instance']): row['state'] for row in cli('instances')}
            assert all(states.get(key) == 0 for key in created), states
            assert cli('get', *expected_refs)['typed_values'] == expected_values
            evidence[layout[1]] = check(cli, layout, loop, 0, bus, node)
            if observe_stacks:
                stacks[layout[1]] = observe_stacks(layout[1], [f'core_loop_{i}' for i in loops.values()])
        finally:
            failure = sys.exception()
            try:
                restore_layout(cli, snapshot)
            except Exception as cleanup:
                print(recovery_instruction(RECOVERY_SCRIPT, cli, recovery_file), file=sys.stderr, flush=True)
                if failure is None:
                    raise
                failure.add_note(f'Cleanup also failed: {cleanup}')
                for note in getattr(cleanup, '__notes__', ()):
                    failure.add_note(note)
            else:
                if failure is not None:
                    recovery_file.unlink()
    recovery_file.unlink()
    if report:
        result = {'firmware': info, 'loop_stats': evidence, 'pass': True}
        if observe_stacks:
            result['stacks'] = stacks
        report.write_text(json.dumps(result, indent=2))


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--cli', type=Path, required=True)
    parser.add_argument('--endpoint', default='serial://COM3')
    parser.add_argument('--confirm-bare-board', action='store_true',
                        help='Confirm nothing is attached to GPIO4–5 and GPIO10–15.')
    parser.add_argument('--report', type=Path)
    parser.add_argument('--recovery-file', type=Path, default=Path('build/aux-bus-bench-recovery.json'),
                        help='New file for the preflight layout and recovery settings.')
    parser.add_argument('--restore', type=Path, help='Restore from a retained recovery record, including in safe mode.')
    args = parser.parse_args()
    if not is_serial(args.endpoint) or not (args.confirm_bare_board or args.restore):
        parser.error('requires a serial endpoint and either --confirm-bare-board or --restore')
    cli = Device(args.cli, args.endpoint)
    if args.restore:
        try:
            restore_layout(cli, Snapshot.from_json(json.loads(args.restore.read_text(encoding='utf-8'))), allow_safe_mode=True)
        except Exception:
            print(recovery_instruction(RECOVERY_SCRIPT, cli, args.restore), file=sys.stderr, flush=True)
            raise
        args.restore.unlink()
    else:
        run(cli, args.report, args.recovery_file)
