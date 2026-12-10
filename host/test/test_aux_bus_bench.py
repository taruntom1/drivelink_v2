"""Exercise bench layout recovery with an offline CLI fake."""

from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

import aux_bus_bench as bench
from bench.tests.fakes import BenchCli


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
            with patch.object(bench.saved, 'preflight', cli.preflight), patch.object(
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
