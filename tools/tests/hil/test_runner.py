"""Hardware-free tests for A3 selection, flash safety, retry and evidence."""
from argparse import Namespace
import hashlib
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import Mock, patch
import zlib

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
import hil
import bench_fw
import wsl_serial
from bench import Snapshot, load_inventory, write_json
from bench.lock import LOCK_ENV, OWNER_ENV, BenchLock, BenchLockError, bench_lock_path
from bench.safety import checked_board
from bench.stacks import require_baseline


def ota_bytes(seq, state=2):
    data = bytearray(b'\xff' * 8192)
    head = struct.pack('<I', seq)
    struct.pack_into('<I20xII', data, 0, seq, state, zlib.crc32(head, 0xffffffff))
    return bytes(data)


class HilTest(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.run = Path(temp.name) / 'demo'
        self.run.mkdir()
        self.inventory = load_inventory(hil.ROOT / 'docs/bench.example.toml')
        self.args = Namespace(suite='bare', inventory=self.inventory.path, only=None,
                              lock_path=self.run / 'fixture.lock', ota_baseline=None,
                              ota_candidate=None, stack_baseline=hil.HIL / 'stack_baseline.json')

    def test_collected_cases_match_real_suite_and_only_expression(self):
        cases = hil.collect(self.run, 'test_uart_comm')
        self.assertEqual(len(cases), 22)
        self.assertTrue(all(hil.selected(case, 'nightly') for case in cases))
        self.assertFalse(any(hil.selected(case, 'bare-bench') for case in cases))

    def test_defers_wired_missing_and_insufficient_pool_pins(self):
        case = dict(nodeid='test.py::test_real', image='normal', needs=['bare'],
                    drives=['absent', 'linked'], pool=[9, list(range(9))])
        self.inventory.harness.roles['linked'] = 4
        reasons = hil.case_deferrals(case, self.inventory, {'main': 'COM99'}, self.args)
        self.assertEqual(reasons, ['missing-harness-role: absent',
                                   'gpio-not-declared-unconnected: linked',
                                   'needs 9 eligible unconnected GPIOs for pool check'])

    def test_empty_unsupported_suite_is_reported_without_board_io(self):
        with patch.object(hil, 'collect', return_value=[]), patch.object(hil, 'Device') as connect, \
                patch.object(hil, 'available_ports', return_value={'main': 'COM99', 'console': None}):
            self.args.suite = 'aux-pair'
            report = {'bench': {}, 'boards': {}, 'tests': [], 'run': {}, 'errors': []}
            hil.Run(self.args, self.run, report).execute()
        connect.assert_not_called()
        self.assertEqual(hil.overall(report), 'deferred')
        self.assertIn('aux-pair', report['run']['note'])

    def test_board_identity_verified_before_other_io(self):
        device = Mock()
        device.connect.return_value = dict(device_id='001122334455', firmware_version='0.3.2')
        with self.assertRaisesRegex(RuntimeError, 'expected physical board'):
            checked_board(device, '0123456789ab')
        device.assert_not_called()

    def test_review_and_log_keep_the_original_failure_evidence(self):
        artifact = self.run / 'test.log'
        artifact.touch()
        report = {
            'schema': 1, 'verdict': 'pass-after-rerun', 'errors': [], 'boards': {}, 'stacks': {},
            'run': dict(id='demo', suite='bare', started='2026-12-08', ended='2026-12-08',
                        git={'sha': '1234567890', 'dirty': False}),
            'tests': [dict(verdict='pass-after-rerun', evidence=['test.log'])],
            'restore': dict(attempted=True, image='normal', image_verified=True, layout_verified=True,
                            disarmed=True, bench_refused=True),
            'artifacts': ['test.log'],
        }
        write_json(self.run / 'report.json', report)
        validated = hil.read_report(self.run)
        self.assertIn('1 pass-after-rerun', hil.draft_log(validated, self.run))
        artifact.unlink()
        with self.assertRaisesRegex(ValueError, 'invalid evidence path'):
            hil.read_report(self.run)

    def test_ota_data_refuses_pending_or_wrong_slot(self):
        self.assertEqual(bench_fw.active_slot(b'\xff' * 8192), 0)
        self.assertEqual(bench_fw.active_slot(ota_bytes(2)), 1)
        with self.assertRaisesRegex(ValueError, 'pending'):
            bench_fw.active_slot(ota_bytes(2, 1))
        table = self.run / 'partition.bin'
        table.write_bytes(b'table')
        flash = bench_fw.SlotFlash('COM99', self.inventory.main.device_id, table, self.run / 'flash.log')
        app = self.run / 'test.bin'
        app.write_bytes(b'firmware')
        image = bench_fw.AppImage(app, 'a' * 64, 'v', 'drivelink_v2')
        esp = Mock(CHIP_NAME='ESP32-S3')
        writer = Mock()
        esp.read_mac.return_value = bytes.fromhex(self.inventory.main.device_id)
        loader = esp.run_stub.return_value
        loader.read_flash.side_effect = [b'table', ota_bytes(2)]
        with self.assertRaisesRegex(RuntimeError, 'slot differs'):
            flash.program(esp, 0, image, writer)
        writer.assert_not_called()
        loader.read_flash.side_effect = [b'table', ota_bytes(2)]
        flash.program(esp, 1, image, writer)
        writer.assert_called_once_with(
            ['--baud', '460800', 'write_flash', '0x420000', str(app)], esp=loader)
        writer.reset_mock()
        esp.read_mac.return_value = bytes(6)
        with self.assertRaisesRegex(RuntimeError, 'ROM bootloader did not identify'):
            flash.program(esp, 1, image, writer)
        writer.assert_not_called()

    def test_flash_checks_image_digest(self):
        blob = bytearray(320)
        blob[0], blob[12], blob[23] = 0xe9, 9, 1
        blob[32:36] = bytes.fromhex('3254cdab')
        blob[48:51], blob[80:83] = b'v1\0', b't1\0'
        blob[176:208] = b'\xaa' * 32
        digest = hashlib.sha256(blob).digest()
        path = self.run / 'example.bin'
        path.write_bytes(blob + digest)
        self.assertEqual(bench_fw.app_image(path).elf_sha, 'aa' * 32)
        blob[160] = 5
        path.write_bytes(blob + digest)
        with self.assertRaisesRegex(ValueError, 'SHA-256'):
            bench_fw.app_image(path)

    def test_matching_image_skips_flash_and_failed_flash_clears_active_sha(self):
        report = {'boards': {'main': {'images': []}}}
        run = hil.Run(self.args, self.run, report)
        run.images['normal'] = bench_fw.AppImage(self.run / 'test.bin', 'a' * 64, 'v', 'drivelink_v2')
        run.flash = Mock()
        run.verify = Mock()
        run.active = 'a' * 64
        run.switch('normal')
        run.flash.write.assert_not_called()
        self.assertFalse(report['boards']['main']['images'][0]['flashed'])
        run.active = 'b' * 64
        run.flash.write.side_effect = TimeoutError('interrupted')
        with self.assertRaises(TimeoutError):
            run.switch('normal')
        self.assertIsNone(run.active)

    def test_restore_failure_preserves_guard(self):
        report = {'errors': [], 'restore': {}}
        run = hil.Run(self.args, self.run, report)
        run.guard = self.run / 'recovery.json'
        run.guard.touch()
        run.recovery = {'command': 'recover demo'}
        run.images['normal'] = Mock()
        with patch.object(hil, 'restore_board', side_effect=TimeoutError('offline')):
            run.restore()
        self.assertTrue(run.guard.is_file())
        self.assertEqual(report['restore']['recovery'], 'recover demo')
        self.assertEqual(hil.overall({**report, 'tests': []}), 'error')

    def test_restore_fails_closed_on_wrong_board(self):
        device = Mock()
        device.connect.return_value = {'device_id': 'wrong'}
        flash = Mock()
        with self.assertRaisesRegex(RuntimeError, 'wrong board'):
            hil.restore_board(device, flash, 0, Mock(), Snapshot('expected', [], [], []), {})
        flash.write.assert_not_called()

    def test_repairs_only_a_known_test_layout_and_retains_the_record(self):
        batch = self.run / 'normal-initial'
        batch.mkdir()
        path = batch / 'layout-recovery.json'
        snapshot = Snapshot('0123456789ab', [], [], [], [(112, 'temporary')])
        write_json(path, snapshot.to_json())
        device = Mock()
        with patch.object(hil, 'restore') as repair:
            with self.assertRaisesRegex(RuntimeError, 'wrong device ID'):
                hil.repair_test_layout(device, self.run, '998877665544')
            repair.assert_not_called()
            self.assertTrue(hil.repair_test_layout(device, self.run, snapshot.device_id))
            repair.assert_called_once_with(device, snapshot, allow_safe_mode=True, abort_capture=True)
        self.assertFalse(path.exists())
        self.assertTrue(path.with_suffix('.restored.json').exists())

    def test_batch_rerun_keeps_both_junit_files_and_verdicts(self):
        node = 'test_example.py::test_case'
        run = hil.Run(self.args, self.run, {'stacks': {}})
        run.lock = Mock(path=self.args.lock_path, info=Mock(token='owner'))
        run.inventory, run.cli, run.stack_file = self.inventory, self.run / 'cli', self.args.stack_baseline
        run.slot, run.images = 0, {'normal': Mock(elf_sha='a' * 64)}
        run.probes = {}
        row = dict(id=node, attempts=[], reasons=[], duration_s=0, evidence=[])

        def fake_pytest(argv, logfile, **kwargs):
            destination = logfile.parent
            final = 'rerun' in destination.name
            phases = [
                {'phase': phase, 'outcome': 'passed' if final or phase != 'call' else 'failed',
                 'duration_s': 1} for phase in ('setup', 'call', 'teardown')
            ]
            (destination / 'junit.xml').touch()
            write_json(destination / 'session.json', {'results': {node: phases}, 'guard_errors': {}})
            write_json(destination / 'deferred.json', {'deferred': []})
            self.assertEqual(kwargs['env'][OWNER_ENV], 'owner')
            self.assertTrue(argv[-1].endswith(node))
            return 0 if final else 1

        with patch.object(hil, 'invoke', side_effect=fake_pytest):
            run.run_group('normal', [row], 'normal-initial')
            self.assertEqual(row['verdict'], 'fail')
            run.run_group('normal', [row], 'normal-rerun-1')
        self.assertEqual(row['verdict'], 'pass-after-rerun')
        self.assertEqual([item['verdict'] for item in row['attempts']], ['fail', 'pass'])
        self.assertEqual(len(list(self.run.glob('*/junit.xml'))), 2)

    def test_stricter_stack_baseline_and_floor(self):
        require_baseline({'diag': 1500}, {'diag': 1756})
        with self.assertRaisesRegex(AssertionError, 'regression'):
            require_baseline({'diag': 1500}, {'diag': 1757})
        with self.assertRaisesRegex(AssertionError, '1024'):
            require_baseline({'diag': 1024}, {})

    def test_parent_delegation_requires_current_pid_and_token(self):
        env = {**os.environ, 'PYTHONPATH': str(hil.HOST_TEST), LOCK_ENV: str(self.args.lock_path)}
        script = 'from bench.lock import bench_lock_path, delegated_owner; delegated_owner(bench_lock_path())'
        with BenchLock(self.args.lock_path) as lock:
            env[OWNER_ENV] = lock.info.token
            matching = subprocess.run([sys.executable, '-c', script], env=env, capture_output=True)
            env[OWNER_ENV] = 'mismatched'
            invalid = subprocess.run([sys.executable, '-c', script], env=env, capture_output=True)
        self.assertEqual(matching.returncode, 0, matching.stderr)
        self.assertNotEqual(invalid.returncode, 0)

    def test_wsl_run_holds_shared_lock_for_entire_lend(self):
        with patch.dict(os.environ, {LOCK_ENV: str(self.args.lock_path)}):
            def lending(ctx, command):
                self.assertEqual(command, ['fake-command'])
                with self.assertRaises(BenchLockError):
                    BenchLock(bench_lock_path()).acquire()
                return 0
            with patch.object(wsl_serial, 'cmd_run', side_effect=lending) as mocked:
                self.assertEqual(wsl_serial.main(['run', 'fake-command']), 0)
                with BenchLock(self.args.lock_path):
                    self.assertEqual(wsl_serial.main(['run', 'fake-command']), wsl_serial.REFUSED)
                mocked.assert_called_once()
        self.assertFalse(self.args.lock_path.exists())


if __name__ == '__main__':
    unittest.main()
