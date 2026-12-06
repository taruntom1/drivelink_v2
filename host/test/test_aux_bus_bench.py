"""Exercise bench layout recovery with an offline CLI fake."""

from contextlib import redirect_stderr
from io import StringIO
import json
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

import aux_bus_bench as bench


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
                self.info['flags'] |= bench.SAFE_MODE
            raise AssertionError(f'original bench failure ({failure})')
        return self.connect()

    def __call__(self, op, *args):
        self.connect()
        if op == 'info':
            return self.info
        if op == 'types':
            return [{'type': t, 'name': name} for t, name in (
                (bench.SPI, 'bus.spi'), (bench.I2C, 'bus.i2c'),
                (bench.LINK, 'link.aux'), (bench.SERVO, 'actuator.aux_servo_pwm'))]
        if op == 'status':
            return {'arm_state': 0}
        if op == 'groups':
            return {'groups': []}
        if op in ('disarm', 'sub-clear'):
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
                self.info['flags'] &= ~bench.SAFE_MODE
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
        return self.info, self.original, list(self.original_values), list(self.original_values.values())


class RecoveryTest(unittest.TestCase):
    def test_configure_separates_pending_modules_and_live_rate(self):
        writes = []

        def cli(op, *args):
            if op == 'add':
                return {'instance': 0}
            self.assertEqual(op, 'set')
            writes.append(args)

        def assignments(_cli, type_id, instance, **params):
            return [f'{type_id}:{instance}:{name}={value}' for name, value in params.items()]

        with patch.object(bench, 'assignments', assignments):
            _, _, _, config = bench.configure(cli, bench.LAYOUTS[0], 0)
        self.assertEqual(writes, [tuple(config[:-1]), ('5:0:1=500',)])

    def test_restore_a_board_with_a_disarming_fault_latched(self):
        class FaultedCli(BenchCli):
            def __init__(self):
                super().__init__()
                self.faulted = True

            def __call__(self, op, *args):
                if op == 'status' and self.faulted:
                    return {'arm_state': 2}
                result = super().__call__(op, *args)
                if op == 'reboot':
                    self.faulted = False
                return result

        cli = FaultedCli()
        info, original, refs, values = cli.preflight(cli)
        cli.setup_layout(bench.LAYOUTS[0], 0)
        cli.reboot()
        cli.faulted = True
        record = dict(device_id=info['device_id'], instances=original, refs=refs, values=values,
                      temporary=bench.devices(bench.LAYOUTS[0]))
        bench.restore_layout(cli, record)
        self.assertEqual(cli.running, original)
        self.assertFalse(cli.faulted)

    def test_original_failure_survives_unreachable_or_safe_mode_cleanup(self):
        for failure in ('offline', 'safe'):
            with self.subTest(failure=failure), tempfile.TemporaryDirectory() as directory:
                cli = BenchCli()
                cli.fail_reboot = failure
                record = Path(directory) / 'recovery.json'
                errors = StringIO()
                with patch.object(bench, 'preflight', cli.preflight), patch.object(
                        bench, 'configure', lambda device, layout, loop: device.setup_layout(layout, loop)), redirect_stderr(errors):
                    with self.assertRaisesRegex(AssertionError, 'original bench failure') as exc:
                        bench.run(cli, None, record)

                self.assertTrue(record.exists())
                self.assertIn('--restore', errors.getvalue())
                self.assertIn(str(record.resolve()), errors.getvalue())
                self.assertTrue(any('Cleanup also failed' in note for note in exc.exception.__notes__))
                self.assertEqual(len(cli.saved), 5)
                cli.offline = False
                snapshot = json.loads(record.read_text(encoding='utf-8'))
                bench.restore_layout(cli, snapshot, allow_safe_mode=True)
                self.assertEqual(cli.running, cli.original)
                self.assertEqual(cli.values, cli.original_values)
                self.assertEqual(cli.info['flags'], 0)

    def test_cleanup_reconciles_a_remove_with_missing_response(self):
        cli = BenchCli()
        cli.setup_layout(bench.LAYOUTS[0], 0)
        cli.reboot()
        cli.fail_remove = True
        snapshot = dict(device_id=cli.info['device_id'], instances=cli.original,
                        refs=list(cli.original_values), values=list(cli.original_values.values()),
                        temporary=bench.devices(bench.LAYOUTS[0]))
        bench.restore_layout(cli, snapshot)
        self.assertEqual(cli.removals, [(bench.SERVO, 0), (bench.LINK, 0), (bench.SPI, 0)])
        self.assertEqual(cli.running, cli.original)

    def test_each_transport_runs_in_isolation_and_restores_before_the_next(self):
        cli = BenchCli()
        checked = []

        def check(device, layout, loop, group, bus, node):
            key = layout[1]
            labels = {(row['type'], row['label']) for row in device.running if row['type'] != 5}
            self.assertEqual(labels, set(bench.devices(layout)))
            self.assertEqual(group, 0)
            checked.append(key)
            return []

        with tempfile.TemporaryDirectory() as directory:
            record = Path(directory) / 'recovery.json'
            with patch.object(bench, 'preflight', cli.preflight), patch.object(
                    bench, 'configure', lambda device, layout, loop: device.setup_layout(layout, loop)), patch.object(
                    bench, 'check', check):
                bench.run(cli, None, record)
            self.assertFalse(record.exists())
        self.assertEqual(checked, ['spi', 'i2c'])
        self.assertEqual(cli.running, cli.original)
        self.assertEqual(cli.values, cli.original_values)

    def test_arm_blockers_include_only_active_arm_interlocks(self):
        def cli(op):
            return {
                'codes': [{'source': 1, 'code': 2, 'flags': 2}, {'source': 1, 'code': 3, 'flags': 4},
                          {'source': 1, 'code': 4, 'flags': 2}, {'source': 1, 'code': 5, 'flags': 1}],
                'diag-entries': [{'source': 1, 'code': 2, 'state': 3, 'instance': 8},
                                 {'source': 1, 'code': 3, 'state': 2, 'instance': 9},
                                 {'source': 1, 'code': 4, 'state': 1, 'instance': 9},
                                 {'source': 1, 'code': 5, 'state': 3, 'instance': 9}],
            }[op]

        self.assertEqual(bench.arm_blockers(cli), {(1, 2, 8), (1, 3, 9)})


if __name__ == '__main__':
    unittest.main()
