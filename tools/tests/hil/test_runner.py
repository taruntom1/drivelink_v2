"""Hardware-free tests for A3 selection, flash safety, retry and evidence."""
from argparse import Namespace
from contextlib import redirect_stderr, redirect_stdout
import hashlib
import io
import json
import os
from pathlib import Path
import socket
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
from bench.lock import LOCK_ENV, OWNER_ENV, BenchLock, BenchLockError, bench_lock_path, recovery_path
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
            with BenchLock(self.args.lock_path) as lock:
                hil.Run(self.args, self.run, report).execute(lock)
        connect.assert_not_called()
        self.assertEqual(hil.overall(report), 'deferred')
        self.assertIn('aux-pair', report['run']['note'])

    def run_for_ci(self):
        self.args.ci_result = self.run / 'ci-result.json'
        self.args.build_host = True
        result = hil.run(self.args)
        return result, json.loads(self.args.ci_result.read_text(encoding='utf-8'))

    def test_ci_busy_does_not_build_or_discover_ports(self):
        receipt = self.run / 'ci-result.json'
        # Exercise the private nightly workflow's public command line.
        argv = ['run', '--suite', 'nightly', '--build-host', '--lock-path', str(self.args.lock_path),
                '--inventory', str(self.inventory.path), '--ci-result', str(receipt)]
        with BenchLock(self.args.lock_path), patch.object(hil, 'invoke') as invoke, \
                patch.object(hil, 'available_ports') as ports:
            self.assertEqual(hil.main(argv), 0)
        self.assertEqual(json.loads(receipt.read_text(encoding='utf-8')), {'status': 'busy'})
        invoke.assert_not_called()
        ports.assert_not_called()
        self.assertEqual(list(self.run.glob('*/report.json')), [])

    def test_ci_corrupt_lock_and_pending_recovery_are_errors(self):
        for corrupt in (True, False):
            with self.subTest(corrupt=corrupt), patch.object(hil, 'invoke') as invoke, \
                    patch.object(hil, 'available_ports') as ports:
                if corrupt:
                    write_json(self.args.lock_path, {'token': 'private-owner-token'})
                else:
                    write_json(recovery_path(self.args.lock_path), {})
                code, result = self.run_for_ci()
                self.args.lock_path.unlink(missing_ok=True)
                self.assertEqual((code, result['status'], result['verdict']), (3, 'reported', 'error'))
                report = hil.read_report(Path(result['report_dir']))
                self.assertIn('malformed bench lock' if corrupt else 'unresolved bench recovery',
                              report['errors'][0])
                self.assertNotIn('private-owner-token', str(report))
                invoke.assert_not_called()
                ports.assert_not_called()

    def test_ci_build_holds_reclaimed_lock_and_reports_failure(self):
        write_json(self.args.lock_path, dict(pid=123, host=socket.gethostname(), command='old run',
                                            started='2026-12-08', token='stale-token', platform=sys.platform))

        def broken_build(argv, logfile, *, timeout):
            with self.assertRaises(BenchLockError):
                BenchLock(self.args.lock_path).acquire()
            self.assertEqual(argv[2:], ['--only', 'host-win', '--force'])
            logfile.write_text('build failed', encoding='utf-8')
            return 1

        with patch('bench.lock._pid_alive', side_effect=lambda pid: pid == os.getpid()), \
                patch.object(hil, 'invoke', side_effect=broken_build), patch.object(hil, 'available_ports') as ports:
            code, result = self.run_for_ci()
        self.assertEqual((code, result['status'], result['verdict']), (3, 'reported', 'error'))
        report = hil.read_report(Path(result['report_dir']))
        self.assertIn('host-validation.log', report['artifacts'])
        self.assertEqual(report['bench']['stale_takeover']['reason'], 'stale_pid')
        self.assertNotIn('token', report['bench']['lock'])
        self.assertNotIn('token', report['bench']['stale_takeover']['previous'])
        self.assertFalse(self.args.lock_path.exists())
        ports.assert_not_called()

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
            'tests': [dict(verdict='pass-after-rerun', rerun=True, evidence=['test.log'])],
            'restore': dict(attempted=True, image='normal', image_verified=True, layout_verified=True,
                            disarmed=True, bench_refused=True),
            'artifacts': ['test.log'],
        }
        write_json(self.run / 'report.json', report)
        validated = hil.read_report(self.run)
        row = hil.draft_log(validated, self.run)
        self.assertIn('1 pass-after-rerun', row)
        self.assertIn('1 test needed a rerun', row)
        self.assertEqual(hil.summary(validated), '1 pass-after-rerun; 1 rerun')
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
        loader.sync_stub_detected = False  # a Mock attribute is truthy unless set
        flash.program(esp, 1, image, writer)
        self.assertIs(loader.sync_stub_detected, True)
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
        run.flash = Mock()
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
            self.assertEqual(kwargs['env'][LOCK_ENV], str(self.args.lock_path))
            self.assertTrue(argv[-1].endswith(node))
            return 0 if final else 1

        with patch.object(hil, 'invoke', side_effect=fake_pytest):
            run.run_group('normal', [row], 'normal-initial')
            self.assertEqual(row['verdict'], 'fail')
            run.run_group('normal', [row], 'normal-rerun-1')
        run.flash.mark.assert_called_with(True)
        self.assertEqual(row['verdict'], 'pass-after-rerun')
        self.assertEqual([item['verdict'] for item in row['attempts']], ['fail', 'pass'])
        self.assertEqual(len(list(self.run.glob('*/junit.xml'))), 2)

    def test_stricter_stack_baseline_and_floor(self):
        require_baseline({'diag': 1500}, {'diag': 1756})
        with self.assertRaisesRegex(AssertionError, 'regression'):
            require_baseline({'diag': 1500}, {'diag': 1757})
        with self.assertRaisesRegex(AssertionError, '1024'):
            require_baseline({'diag': 1024}, {})

    def test_delegation_requires_the_live_owner_token_through_an_intermediate_process(self):
        env = {**os.environ, 'PYTHONPATH': str(hil.HOST_TEST), LOCK_ENV: str(self.args.lock_path)}
        script = 'from bench.lock import bench_lock_path, delegated_owner; delegated_owner(bench_lock_path())'
        # A Windows venv python.exe starts the real interpreter as its own child.
        launcher = f'import subprocess, sys; sys.exit(subprocess.call([sys.executable, "-c", {script!r}]))'
        with BenchLock(self.args.lock_path) as lock:
            token = env[OWNER_ENV] = lock.info.token
            matching = subprocess.run([sys.executable, '-c', script], env=env, capture_output=True)
            nested = subprocess.run([sys.executable, '-c', launcher], env=env, capture_output=True)
            env[OWNER_ENV] = 'mismatched'
            invalid = subprocess.run([sys.executable, '-c', script], env=env, capture_output=True)
        env[OWNER_ENV] = token
        released = subprocess.run([sys.executable, '-c', script], env=env, capture_output=True)
        self.assertEqual(matching.returncode, 0, matching.stderr)
        self.assertEqual(nested.returncode, 0, nested.stderr)
        self.assertNotEqual(invalid.returncode, 0)
        self.assertNotEqual(released.returncode, 0)

    def test_slot_flash_uses_the_exported_python_and_reports_a_refusal_before_the_port(self):
        table, app = self.run / 'partition-table.bin', self.run / 'normal.bin'
        table.write_bytes(b'table')
        app.write_bytes(b'app')
        flash = bench_fw.SlotFlash('COM99', self.inventory.main.device_id, table, self.run / 'flash.log')
        with BenchLock(self.args.lock_path) as lock:
            flash.lock = lock
            write_json(recovery_path(lock.path), dict(run=str(self.run), device_id='000000000000', slot=0,
                                                      partition_sha='0' * 64))
            env = {**os.environ, 'PATH': 'exported-idf-path'}
            with patch.object(bench_fw.validate, 'idf_env', return_value=env), \
                    patch.object(bench_fw.shutil, 'which', return_value=sys.executable) as which:
                with self.assertRaises(bench_fw.FlashNotStarted):
                    flash.write(0, bench_fw.AppImage(app, 'a' * 64, 'v', 'drivelink_v2'))
            which.assert_called_once_with('python', path='exported-idf-path')
            with patch.object(bench_fw.validate, 'idf_env', return_value=env), \
                    patch.object(bench_fw.shutil, 'which', return_value=None):
                with self.assertRaisesRegex(RuntimeError, 'ESP-IDF python not found'):
                    flash.write(0, bench_fw.AppImage(app, 'a' * 64, 'v', 'drivelink_v2'))
        log = (self.run / 'flash.log').read_text(encoding='utf-8')
        self.assertIn('REFUSED before opening the port', log)
        self.assertNotIn('requires the live bench lock', log)  # delegation itself passed

    def test_stub_reuse_needs_esptool_4_internals(self):
        class Loader4:
            sync_stub_detected = False

        bench_fw.require_stub_reuse('4.11.dev2', Loader4)
        with self.assertRaisesRegex(RuntimeError, 'esptool 4.x .* found 5.0.0'):
            bench_fw.require_stub_reuse('5.0.0', Loader4)
        with self.assertRaisesRegex(RuntimeError, 'found 4.9'):
            bench_fw.require_stub_reuse('4.9', object)

        # A refusal there is reported as NOT_STARTED, before detect_chip opens the port.
        with patch.object(bench_fw, 'prepare_slot_flash',
                          side_effect=RuntimeError('esptool 4.x ... found 5.0.0')),                 redirect_stdout(io.StringIO()) as out:
            self.assertEqual(bench_fw.slot_flash(['COM99']), bench_fw.NOT_STARTED)
        self.assertIn('REFUSED before opening the port', out.getvalue())

    def guarded(self, mutated=False):
        guard = self.run / 'bench-recovery.json'
        record = dict(command='recover demo', mutated=mutated, original_sha='b' * 64)
        write_json(guard, record)
        return guard, record

    def test_guarded_flash_records_a_possible_write_and_reverts_only_a_refusal(self):
        guard, record = self.guarded()
        flash = hil.GuardedFlash(Mock(), guard, record)
        flash.flash.write.side_effect = bench_fw.FlashNotStarted('refused')
        with self.assertRaises(bench_fw.FlashNotStarted):
            flash.write(0, Mock())
        self.assertFalse(hil.read_json(guard)['mutated'])
        flash.flash.write.side_effect = RuntimeError('esptool failed mid-write')
        with self.assertRaises(RuntimeError):
            flash.write(0, Mock())
        self.assertTrue(hil.read_json(guard)['mutated'])
        flash.flash.write.side_effect = bench_fw.FlashNotStarted('refused')
        with self.assertRaises(bench_fw.FlashNotStarted):
            flash.write(0, Mock())
        self.assertTrue(hil.read_json(guard)['mutated'])  # an earlier write still counts

    def restore_run(self, mutated):
        report = {'errors': [], 'restore': {}, 'tests': []}
        run = hil.Run(self.args, self.run, report)
        run.guard, run.recovery = self.guarded(mutated)
        run.images['normal'] = Mock()
        run.slot, run.snapshot, run.device = 0, Mock(), Mock()
        return run, report

    def test_unchanged_board_clears_the_record_when_the_restore_write_cannot_start(self):
        run, report = self.restore_run(mutated=False)
        with patch.object(hil, 'restore_board', side_effect=bench_fw.FlashNotStarted('no esptool')), \
                patch.object(hil, 'board_unchanged') as unchanged:
            run.restore()
        unchanged.assert_called_once_with(run.device, run.snapshot, 0, 'b' * 64)
        self.assertFalse(run.guard.exists())
        self.assertTrue(report['restore']['unchanged_verified'])
        self.assertEqual(hil.overall(report), 'error')  # the restore itself still failed
        self.assertIn('unchanged', hil.draft_log({**report, 'verdict': 'error', 'boards': {}, 'stacks': {},
                                                  'run': dict(id='demo', suite='bare', started='2026-12-08',
                                                              git={'sha': '1234567'})}, self.run))

    def test_changed_or_unverified_board_keeps_the_record(self):
        for mutated, check in ((True, None), (False, RuntimeError('layout differs'))):
            run, report = self.restore_run(mutated)
            with patch.object(hil, 'restore_board', side_effect=RuntimeError('flash failed')), \
                    patch.object(hil, 'board_unchanged', side_effect=check) as unchanged:
                run.restore()
            self.assertTrue(run.guard.exists())
            self.assertEqual(report['restore']['recovery'], 'recover demo')
            self.assertEqual(unchanged.called, not mutated)

    def test_interrupted_restore_keeps_the_record_and_reports_the_command(self):
        run, report = self.restore_run(mutated=False)
        with patch.object(hil, 'restore_board', side_effect=KeyboardInterrupt), \
                patch.object(hil, 'board_unchanged') as unchanged:
            with self.assertRaises(KeyboardInterrupt):
                run.restore()
        unchanged.assert_not_called()
        self.assertTrue(run.guard.exists())
        self.assertEqual(report['restore']['recovery'], 'recover demo')
        self.assertIn('restore interrupted', report['errors'])

    def test_restore_disarms_and_flashes_a_board_with_a_latched_fault(self):
        states = iter([1, 2, 2])

        class Board:
            calls = []

            def connect(self, timeout=20):
                return {'device_id': '0123456789ab'}

            def __call__(self, op, *args, **kwargs):
                self.calls.append(op)
                if op == 'ota-status':
                    return dict(running_slot=0, boot_slot=0, state=0, pending_confirm=False, elf_sha256='b' * 64)
                if op == 'status':
                    return {'arm_state': next(states)}
                return {}

        board, flash = Board(), Mock()
        flash.write.side_effect = RuntimeError('stop after the write decision')
        with self.assertRaisesRegex(RuntimeError, 'stop after'):
            hil.restore_board(board, flash, 0, Mock(elf_sha='a' * 64),
                              Snapshot('0123456789ab', [], [], []), {}, recovery_root=self.run)
        self.assertIn('disarm', board.calls)
        flash.write.assert_called_once()

    def test_restore_refuses_to_flash_a_board_that_stays_armed(self):
        board = Mock()
        board.connect.return_value = {'device_id': '0123456789ab'}

        def call(op, *args, **kwargs):
            if op == 'ota-status':
                return dict(running_slot=0, boot_slot=0, state=0, pending_confirm=False, elf_sha256='b' * 64)
            return {'arm_state': 1} if op == 'status' else {}

        board.side_effect = call
        flash = Mock()
        with patch.object(hil, 'wait_until', side_effect=AssertionError('timed out')):
            with self.assertRaisesRegex(RuntimeError, 'not disarmed'):
                hil.restore_board(board, flash, 0, Mock(elf_sha='a' * 64),
                                  Snapshot('0123456789ab', [], [], []), {}, recovery_root=self.run)
        flash.write.assert_not_called()

    def test_run_folders_sit_beside_the_shared_lock(self):
        self.assertEqual(hil.runs_root(self.args.lock_path), self.run)
        self.assertEqual(hil.run_directory('20261208-000000-abcdef0', self.args.lock_path),
                         (self.run / '20261208-000000-abcdef0').resolve())

    def test_wsl_run_holds_shared_lock_for_entire_lend(self):
        with patch.dict(os.environ, {LOCK_ENV: str(self.args.lock_path)}):
            def lending(ctx, command):
                self.assertEqual(command, ['fake-command'])
                held = BenchLock(bench_lock_path()).path.read_text(encoding='utf-8')
                self.assertIn(os.environ[OWNER_ENV], held)  # the lent command may use the bench
                with self.assertRaises(BenchLockError):
                    BenchLock(bench_lock_path()).acquire()
                return 0
            with patch.object(wsl_serial, 'cmd_run', side_effect=lending) as mocked:
                self.assertEqual(wsl_serial.main(['run', 'fake-command']), 0)
                with BenchLock(self.args.lock_path):
                    self.assertEqual(wsl_serial.main(['run', 'fake-command']), wsl_serial.REFUSED)
                mocked.assert_called_once()
        self.assertFalse(self.args.lock_path.exists())

    def test_affected_component_mappings_escalation_and_fallback(self):
        servo = hil.select_affected('origin/main', files=['firmware/components/mod_servo/src/servo_pwm.cpp'])
        self.assertEqual(servo['suite'], 'bare')
        self.assertEqual(servo['only'], 'test_servo or test_hardware_smoke or test_conformance')

        motor = hil.select_affected('origin/main', files=['firmware/components/mod_motor/src/pwm_dir.cpp'])
        self.assertEqual(motor['suite'], 'bare-bench')
        self.assertEqual(motor['only'], 'test_motor or test_hardware_smoke or test_conformance')

        imu = hil.select_affected('origin/main', files=['firmware/components/mod_imu_bno055/src/module.cpp'])
        self.assertEqual(imu['suite'], 'bare')
        self.assertEqual(imu['only'], 'test_imu or test_hardware_smoke or test_conformance')

        aux = hil.select_affected('origin/main', files=['firmware/components/mod_aux_link/src/engine.cpp'])
        self.assertEqual(aux['suite'], 'bare')
        self.assertEqual(aux['only'], 'test_aux or test_hardware_smoke or test_conformance')
        self.assertEqual(aux['notes'], ['aux cases need the aux-pair suite (Phase E); deferred on a bare bench'])

        for path in ('firmware/platforms/esp_idf/bus_master_idf/src/i2c.cpp',
                     'firmware/components/mod_bus/include/mod_bus/i2c_ports.hpp'):
            with self.subTest(path=path):
                selected = hil.select_affected('origin/main', files=[path])
                self.assertEqual((selected['suite'], selected['only']),
                                 ('bare', 'test_aux or test_imu or test_hardware_smoke or test_conformance'))

        for path in ('firmware/platforms/esp_idf/motor_hal/src/esp_motor.cpp',
                     'firmware/platforms/esp_idf/module_adapters_idf/src/motor_hw_idf.cpp'):
            with self.subTest(path=path):
                selected = hil.select_affected('origin/main', files=[path])
                self.assertEqual((selected['suite'], selected['only']), (motor['suite'], motor['only']))

        # Link and its device dependencies also need the UART app. Test-only changes narrow.
        uart = hil.select_affected('origin/main', files=['firmware/test/uart_comm/pytest_uart_comm.py'])
        self.assertEqual(uart['suite'], 'nightly')
        self.assertIsNone(uart['only'])
        uart_test = hil.select_affected('origin/main', files=['host/test/hil/test_uart_comm.py'])
        self.assertEqual((uart_test['suite'], uart_test['only']), ('nightly', 'test_uart_comm'))
        for path in ('firmware/components/link/src/link.cpp',
                     'firmware/platforms/esp_idf/uart_comm/src/uart_transport.cpp',
                     'firmware/components/rtos_util/include/rtos_sync.hpp',
                     'firmware/components/core_os/backend/freertos/src/rtos_sync.cpp',
                     'firmware/platforms/esp_idf/rtos_util/src/task_platform.cpp',
                     'firmware/components/core_os/include/core_os/clock.hpp',
                     'firmware/platforms/esp_idf/core_os/src/clock.cpp'):
            with self.subTest(path=path):
                selected = hil.select_affected('origin/main', files=[path])
                self.assertEqual((selected['suite'], selected['only']), ('nightly', None))

        mock = hil.select_affected('origin/main', files=['firmware/components/mod_mock/src/modules.cpp'])
        self.assertEqual(mock['suite'], 'bare')
        self.assertIn('test_conformance', mock['only'])

        # Escalates suite and merges unique -k terms.
        merged = hil.select_affected(
            'origin/main',
            files=[
                'firmware/components/mod_servo/src/servo_pwm.cpp',
                'firmware/components/mod_motor/src/pwm_dir.cpp',
            ],
        )
        self.assertEqual(merged['suite'], 'bare-bench')
        self.assertEqual(merged['only'], 'test_motor or test_hardware_smoke or test_conformance or test_servo')

        # Core clears narrow -k filter and runs full bare-bench suite.
        core = hil.select_affected(
            'origin/main',
            files=[
                'firmware/components/mod_servo/src/servo_pwm.cpp',
                'firmware/components/core/src/core.cpp',
            ],
        )
        self.assertEqual(core['suite'], 'bare-bench')
        self.assertIsNone(core['only'])

        # Uncovered firmware path falls back to full bare.
        fw_other = hil.select_affected('origin/main', files=['firmware/components/new_widget/src/widget.cpp'])
        self.assertEqual(fw_other['suite'], 'bare')
        self.assertIsNone(fw_other['only'])

        # The wire library, harness and runner run under every case: full bare-bench.
        for path in ('protocol/defs/actuator.servo_pwm.yaml', 'host/test/hil/_conformance.py',
                     'host/test/bench/layout.py', 'tools/hil.py', 'tools/bench_fw.py', 'host/test/aux_bus_bench.py',
                     'firmware/targets/esp32s3/main/main.cpp', 'firmware/targets/esp32s3/CMakeLists.txt',
                     'firmware/targets/esp32s3/partitions.csv', 'firmware/targets/esp32s3/sdkconfig.defaults'):
            selection = hil.select_affected('origin/main', files=[path])
            self.assertEqual((selection['suite'], selection['only']), ('bare-bench', None), path)

        # Smoke scripts map to the tests that import them.
        servo_smoke = hil.select_affected('origin/main', files=['host/test/servo_smoke.py'])
        self.assertEqual((servo_smoke['suite'], servo_smoke['only']), ('bare', 'test_servo'))
        motor_smoke = hil.select_affected('origin/main', files=['host/test/motor_smoke.py'])
        self.assertEqual(motor_smoke['suite'], 'bare-bench')
        self.assertEqual(motor_smoke['only'], 'test_motor or test_aux or test_capture or test_servo or test_testgen')
        other = hil.select_affected('origin/main', files=['host/test/new_helper.py'])
        self.assertEqual((other['suite'], other['only']), ('bare', None))

    def test_affected_ignores_non_hil_paths_and_skips_board_io(self):
        none = hil.select_affected('origin/main', files=[
            'docs/bench.md', 'plans/hil_automation/roadmap.md', 'host/gui/Main.qml', 'firmware/README.md',
            'firmware/components/core/README.md', 'firmware/test/native/test_core.cpp',
            'host/test/hil/tests/test_conformance_unit.py', 'host/test/bench/tests/test_lock.py',
            'host/test/test_aux_bus_bench.py'])
        self.assertIsNone(none['suite'])
        self.assertIsNone(none['only'])
        self.assertEqual(none['matched'], [])

        with patch.object(hil, 'select_affected', return_value=none), \
                patch.object(hil, 'load_inventory') as inv, \
                patch.object(hil, 'collect') as collect, \
                patch.object(hil, 'Device') as device, \
                patch.object(hil, 'runs_root', return_value=self.run):
            code = hil.run(Namespace(
                affected='origin/main', worktree=False, lock_path=self.args.lock_path,
                inventory=self.inventory.path, cli=None, suite=None, only=None,
                probe_async=None, probe_link=None, stack_baseline=self.args.stack_baseline,
                ota_baseline=None, ota_candidate=None,
            ))
        self.assertEqual(code, 0)
        inv.assert_not_called()
        collect.assert_not_called()
        device.assert_not_called()
        self.assertEqual(list(self.run.glob('*/report.json')), [])  # no run folder, nothing to log

    def test_affected_git_error_exits_3_and_worktree_unions_paths(self):
        error = subprocess.CalledProcessError(128, ['git'], stderr=b'bad rev')
        with patch.object(hil.validate, 'git', side_effect=error):
            with self.assertRaisesRegex(RuntimeError, 'git diff failed: bad rev; pass --suite instead'):
                hil.select_affected('bad-ref')
            stderr = io.StringIO()
            with redirect_stderr(stderr), patch.object(hil, 'runs_root', return_value=self.run):
                self.assertEqual(hil.main(['run', '--affected', 'bad-ref',
                                           '--lock-path', str(self.args.lock_path)]), hil.EXIT['error'])
                self.assertEqual(hil.main(['affected', 'bad-ref']), hil.EXIT['error'])
        self.assertIn('git diff failed', stderr.getvalue())
        self.assertEqual(list(self.run.glob('*/report.json')), [])

        renamed = []
        with patch.object(hil.validate, 'git', side_effect=lambda *args: renamed.append(args) or b''):
            hil.changed_files('origin/main', worktree=True)
        self.assertTrue(all('--no-renames' in args for args in renamed if args[0] == 'diff'))

        responses = [
            b'docs/notes.md\x00',
            b'firmware/components/mod_servo/a.cpp\x00',
            b'firmware/components/mod_imu_bno055/b.cpp\x00',
            b'host/test/hil/test_conformance.py\x00',
        ]
        with patch.object(hil.validate, 'git', side_effect=responses) as git_mock:
            paths = hil.changed_files('origin/main', worktree=True)
        self.assertEqual(git_mock.call_count, 4)
        self.assertEqual(paths, [
            'docs/notes.md',
            'firmware/components/mod_imu_bno055/b.cpp',
            'firmware/components/mod_servo/a.cpp',
            'host/test/hil/test_conformance.py',
        ])

    def test_affected_cli_flags_and_subcommand(self):
        with redirect_stderr(io.StringIO()):
            with self.assertRaises(SystemExit):
                hil.main(['run', '--affected', 'origin/main', '--suite', 'bare'])
            with self.assertRaises(SystemExit):
                hil.main(['run', '--affected', 'origin/main', '--only', 'test_core'])
            with self.assertRaises(SystemExit):
                hil.main(['run', '--worktree'])

        stdout = io.StringIO()
        sample = {
            'base': 'origin/main', 'worktree': True, 'suite': 'bare', 'only': 'test_servo or test_conformance',
            'files': ['firmware/components/mod_servo/x.cpp'],
            'matched': ['firmware/components/mod_servo/x.cpp'],
            'reason': '1 affected file(s)',
        }
        with patch.object(hil, 'select_affected', return_value=sample), redirect_stdout(stdout):
            code = hil.main(['affected', 'origin/main', '--worktree', '--json'])
        self.assertEqual(code, 0)
        parsed = json.loads(stdout.getvalue())
        self.assertEqual(parsed['suite'], 'bare')
        self.assertEqual(parsed['only'], 'test_servo or test_conformance')


if __name__ == '__main__':
    unittest.main()
