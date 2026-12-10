"""Offline CLI model for saved and pending bench layouts."""
from pathlib import Path

import aux_bus_bench as bench
from bench import Snapshot
from bench.layout import SAFE_MODE


class BenchCli:
    endpoint = 'serial://COM3'
    cli_path = Path('drivelink-cli')

    def __init__(self):
        self.info = {
            'device_id': 'test-board', 'firmware_version': 'test-fw', 'flags': 0,
            'loops': [{'id': 0, 'realtime': True}, {'id': 1, 'realtime': False}],
        }
        self.original = [dict(type=5, instance=i, loop=255, label=label, state=0)
                         for i, label in enumerate(('control', 'sensor'))]
        self.original_values = {'5:0:1': 1000, '5:1:1': 100, '0:0:4': 200}
        self.running = list(self.original)
        self.pending = list(self.original)
        self.saved = list(self.original)
        self.values = dict(self.original_values)
        self.fail_reboot = ''
        self.offline = False
        self.removals = []
        self.fail_remove = False
        self.commands = []

    def connect(self):
        if self.offline:
            raise ConnectionError('serial device unavailable')
        return self.info

    def reboot(self):
        self('save')
        self('reboot')
        if self.fail_reboot:
            failure = self.fail_reboot
            self.fail_reboot = ''
            self.offline = failure == 'offline'
            if failure == 'safe':
                self.info['flags'] |= SAFE_MODE
            raise AssertionError(f'original bench failure ({failure})')
        return self.connect()

    def __call__(self, op, *args):
        self.connect()
        self.commands.append((op, *args))
        if op == 'info':
            return self.info
        if op == 'types':
            return [{'type': t, 'name': name} for t, name in (
                (bench.SPI, 'bus.spi'), (bench.I2C, 'bus.i2c'),
                (bench.LINK, 'link.aux'), (bench.SERVO, 'actuator.aux_servo_pwm'))]
        if op == 'status':
            return {'arm_state': 0, 'flags': 0}
        if op == 'groups':
            return {'groups': []}
        if op in ('disarm', 'cmd-clear', 'sub-clear', 'capture-abort'):
            return {}
        if op == 'discard':
            self.pending = list(self.running)
            return {}
        if op == 'instances':
            return self.pending if args else self.running
        if op in ('get', 'get-pending'):
            return {'typed_values': [self.values[r] for r in args]}
        if op == 'set':
            for item in args:
                ref, val = item.split('=')
                self.values[ref] = int(val)
            return {}
        if op == 'remove':
            self.removals.append(args)
            self.pending = [r for r in self.pending if (r['type'], r['instance']) != args]
            if self.fail_remove:
                self.fail_remove = False
                raise ConnectionError('response dropped after remove')
            return {}
        if op == 'save':
            self.saved = list(self.pending)
            return {}
        if op in ('reboot', 'exit-safe-mode'):
            self.running = list(self.saved)
            if op == 'exit-safe-mode':
                self.info['flags'] &= ~SAFE_MODE
            return {}
        raise AssertionError((op, args))

    def setup_layout(self, layout, loop):
        self.pending = list(self.original)
        found = []
        for type_id, label in bench.devices(layout):
            self.pending.append(dict(type=type_id, instance=0, loop=loop, label=label, state=0))
            found.append((type_id, 0))
        ref = f'5:{loop}:1'
        self.values[ref] = layout[3]
        return found, 0, 0, [f'{ref}={layout[3]}']

    def preflight(self, cli):
        return self.info, Snapshot(self.info['device_id'], self.original,
                                   list(self.original_values), list(self.original_values.values()))
