"""Verify restoration and recovery against a fake CLI."""
from contextlib import redirect_stderr
from io import StringIO
import json
import os
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

import aux_bus_bench as aux_bus
from bench import Snapshot, preflight, preserve_layout, restore, save_recovery
from bench.lock import LOCK_ENV
from bench.tests.fakes import BenchCli


def setUpModule():
    # preflight checks the shared bench lock for a physical serial board.
    folder = tempfile.TemporaryDirectory()
    unittest.addModuleCleanup(folder.cleanup)
    patcher = patch.dict('os.environ', {LOCK_ENV: str(Path(folder.name) / 'bench.lock')})
    patcher.start()
    unittest.addModuleCleanup(patcher.stop)


class LayoutTest(unittest.TestCase):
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
        _, snapshot = cli.preflight(cli)
        cli.setup_layout(aux_bus.LAYOUTS[0], 0)
        cli.reboot()
        cli.faulted = True
        snapshot.temporary = list(aux_bus.devices(aux_bus.LAYOUTS[0]))
        restore(cli, snapshot)
        self.assertEqual(cli.running, cli.original)
        self.assertFalse(cli.faulted)

    def test_original_failure_survives_unreachable_or_safe_mode_cleanup(self):
        for failure in ('offline', 'safe'):
            with self.subTest(failure=failure), tempfile.TemporaryDirectory() as directory:
                cli = BenchCli()
                cli.fail_reboot = failure
                record = Path(directory) / 'recovery.json'
                errors = StringIO()
                with patch.object(aux_bus.saved, 'preflight', cli.preflight), patch.object(
                        aux_bus, 'configure', lambda device, layout, loop: device.setup_layout(layout, loop)), redirect_stderr(errors):
                    with self.assertRaisesRegex(AssertionError, 'original bench failure') as exc:
                        aux_bus.run(cli, None, record)

                self.assertTrue(record.exists())
                self.assertIn('--restore', errors.getvalue())
                self.assertIn(str(record.resolve()), errors.getvalue())
                self.assertTrue(any('Cleanup also failed' in note for note in exc.exception.__notes__))
                self.assertEqual(len(cli.saved), 5)
                cli.offline = False
                snapshot = Snapshot.from_json(json.loads(record.read_text(encoding='utf-8')))
                restore(cli, snapshot, allow_safe_mode=True)
                self.assertEqual(cli.running, cli.original)
                self.assertEqual(cli.values, cli.original_values)
                self.assertEqual(cli.info['flags'], 0)

    def test_cleanup_reconciles_a_remove_with_missing_response(self):
        cli = BenchCli()
        cli.setup_layout(aux_bus.LAYOUTS[0], 0)
        cli.reboot()
        cli.fail_remove = True
        _, snapshot = cli.preflight(cli)
        snapshot.temporary = list(aux_bus.devices(aux_bus.LAYOUTS[0]))
        restore(cli, snapshot)
        self.assertEqual(cli.removals, [(aux_bus.SERVO, 0), (aux_bus.LINK, 0), (aux_bus.SPI, 0)])
        self.assertEqual(cli.running, cli.original)

    def test_preflight_refuses_a_pending_runner_recovery_before_any_change(self):
        record = Path(os.environ[LOCK_ENV]).with_name('bench-recovery.json')
        record.write_text('{}', encoding='utf-8')
        self.addCleanup(record.unlink)
        cli = BenchCli()
        with self.assertRaisesRegex(RuntimeError, 'unresolved bench recovery'):
            preflight(cli)
        self.assertEqual(cli.commands, [])

    def test_unexpected_saved_layout_is_never_committed(self):
        cli = BenchCli()
        _, snapshot = preflight(cli)
        cli.running = [*cli.running, dict(type=65, instance=0, loop=1, label='other', state=0)]
        with self.assertRaisesRegex(RuntimeError, 'unexpected saved layout'):
            restore(cli, snapshot)
        self.assertNotIn(('save',), cli.commands)
        self.assertFalse(cli.removals)

    def test_serial_vdev_needs_no_record_and_restores_extra_ref(self):
        cli = BenchCli()
        cli.info['firmware_version'] = 'test-vdev'
        cli.values['0:0:3'] = 100
        info, snapshot = preflight(cli, extra_refs=('0:0:3', '0:0:4'))
        self.assertEqual(snapshot.refs, ['5:0:1', '5:1:1', '0:0:4', '0:0:3'])
        with patch('bench.layout.save_recovery') as write:
            with preserve_layout(cli, info, snapshot):
                cli('set', '0:0:3=200')
            write.assert_not_called()
        self.assertEqual(cli.values['0:0:3'], 100)

    def test_snapshot_round_trip_and_exclusive_record(self):
        cli = BenchCli()
        _, snapshot = preflight(cli)
        snapshot.temporary = [(65, 'bench_bus')]
        snapshot.pending_refs = ['5:0:1']
        with tempfile.TemporaryDirectory() as directory:
            record = Path(directory) / 'recovery.json'
            save_recovery(record, snapshot)
            saved = record.read_bytes()
            with self.assertRaises(FileExistsError):
                save_recovery(record, snapshot)
            self.assertEqual(record.read_bytes(), saved)
            self.assertEqual(Snapshot.from_json(json.loads(saved)), snapshot)
            legacy = snapshot.to_json()
            del legacy['pending_refs']
            self.assertEqual(Snapshot.from_json(legacy).pending_refs, [])

    def test_serial_record_exists_while_test_runs_and_failed_cleanup_retains_it(self):
        cli = BenchCli()
        info, snapshot = preflight(cli)
        with tempfile.TemporaryDirectory() as directory, redirect_stderr(StringIO()) as errors:
            record = Path(directory) / 'recovery.json'
            with self.assertRaisesRegex(ConnectionError, 'serial device unavailable'):
                with preserve_layout(cli, info, snapshot, recovery_file=record):
                    self.assertTrue(record.is_file())
                    cli.offline = True
            self.assertIn('--restore', errors.getvalue())
            self.assertTrue(record.is_file())
