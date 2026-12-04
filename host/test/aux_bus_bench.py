"""Bare-board smoke for the ESP32-S3 aux masters, with no aux connected."""

import argparse
import json
from pathlib import Path

from aux_smoke import BLOCKS_ARM, ENCODER, LINK, LINK_DOWN, diag_active, wait, wiring
from motor_smoke import Device, preflight


SPI, I2C = 0x40, 0x41
OVERLOADED, BUS_FAULT = 2, 3
LAYOUTS = (
    (SPI, 'spi', True, 500, 0, dict(sclk=12, mosi=11, miso=13, cs0=10, boot0=14, clock_hz=1_000_000)),
    (I2C, 'i2c', False, 100, 0x08, dict(sda=4, scl=5, boot0=15, port=0, clock_hz=400_000)),
)


def assignments(cli, type_id, instance, **params):
    ids = {item['name']: item['id'] for item in cli('items', type_id)}
    return [f'{type_id}:{instance}:{ids[name]}={value}' for name, value in params.items()]


def configure(cli, layout, loop, created):
    type_id, name, _, rate, node_id, params = layout
    devices = []
    for module_type, label in ((type_id, 'bus'), (LINK, 'node'), (ENCODER, 'encoder')):
        instance = cli('add', module_type, f'ab_{name}_{label}', loop)['instance']
        created.append((module_type, instance))
        devices.append(instance)
    bus, node, encoder = devices
    config = [*assignments(cli, type_id, bus, **params),
              *assignments(cli, LINK, node, bus=wiring(type_id, bus), node_id=node_id),
              *assignments(cli, ENCODER, encoder, node=wiring(LINK, node), pin_a=1, pin_b=2),
              f'5:{loop}:1={rate}']
    cli('set', *config)
    return bus, node, config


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
    assert diag_active(cli, LINK, LINK_DOWN, node)
    assert cli('arm', code=5)['detail'] == BLOCKS_ARM
    assert cli('status')['arm_state'] == 0

    cli('sub-config', group, loop, max(1, rate // 20), *(f'5:{loop}:{key}' for key in (256, 257, 258, 259)))
    first = cli('sub-stream', group)['typed_values']
    last = cli('sub-stream', group)['typed_values']
    assert last[0] > first[0], (name, first, last)
    print(f'PASS {name}: starts, LinkDown blocks ARM, overload raises and clears', flush=True)
    print(f'{name} loop stats (ticks, overruns, last/max us): {last}', flush=True)
    return last


def run(cli, report):
    info, original, original_refs, original_values = preflight(cli)
    assert not info['firmware_version'].endswith('-vdev'), 'requires device firmware'
    assert cli('status')['arm_state'] == 0, 'requires an initially disarmed board'
    types = {item['type']: item['name'] for item in cli('types')}
    assert all(types.get(type_id) == name for type_id, name in
               ((SPI, 'bus.spi'), (I2C, 'bus.i2c'), (LINK, 'link.aux'), (ENCODER, 'feedback.aux_quadrature')))
    loops = {realtime: next((loop['id'] for loop in info['loops'] if loop['realtime'] == realtime), None)
             for realtime in (True, False)}
    assert None not in loops.values(), 'requires a real-time loop and a non-real-time loop'
    created, tests, config, evidence = [], [], [], {}
    try:
        for layout in LAYOUTS:
            loop = loops[layout[2]]
            bus, node, settings = configure(cli, layout, loop, created)
            tests.append((layout, loop, bus, node))
            config.extend(settings)
        expected_refs = [item.split('=', 1)[0] for item in config]
        expected_values = cli('get-pending', *expected_refs)['typed_values']
        cli.reboot()
        states = {(row['type'], row['instance']): row['state'] for row in cli('instances')}
        assert all(states.get(key) == 0 for key in created), states
        assert cli('get', *expected_refs)['typed_values'] == expected_values
        for group, (layout, loop, bus, node) in enumerate(tests):
            evidence[layout[1]] = check(cli, layout, loop, group, bus, node)
    finally:
        cli.connect()
        cli('disarm')
        cli('sub-clear', 0)
        cli('sub-clear', 1)
        cli('discard')
        running = {(row['type'], row['instance']) for row in cli('instances')}
        for type_id, instance in reversed(created):
            if (type_id, instance) in running:
                cli('remove', type_id, instance)
        cli('set', *(f'{ref}={value}' for ref, value in zip(original_refs, original_values)))
        cli.reboot()
        assert cli('instances') == original
        assert cli('get', *original_refs)['typed_values'] == original_values
        assert cli('status')['arm_state'] == 0
        print('PASS restored original layout and loop settings', flush=True)
    if report:
        report.write_text(json.dumps({'firmware': info, 'loop_stats': evidence, 'pass': True}, indent=2))


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--cli', type=Path, required=True)
    parser.add_argument('--endpoint', default='serial://COM3')
    parser.add_argument('--confirm-bare-board', action='store_true',
                        help='Confirm nothing is attached to GPIO4–5 and GPIO10–15.')
    parser.add_argument('--report', type=Path)
    args = parser.parse_args()
    if not args.confirm_bare_board or not args.endpoint.startswith('serial://'):
        parser.error('requires a serial endpoint and --confirm-bare-board')
    run(Device(args.cli, args.endpoint), args.report)
