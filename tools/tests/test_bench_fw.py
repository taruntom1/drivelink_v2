"""Hardware-free checks of bench flashing isolation and fail-closed guards."""
import contextlib
import io
from pathlib import Path
import sys
import tempfile
import unittest
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import bench_fw
from validation import config, runner, toolchains


class BenchTest(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.root = Path(folder.name)
        self.firmware = self.root / 'firmware'
        self.firmware.mkdir()
        self.normal_config = self.firmware / 'sdkconfig'
        self.normal_config.write_text('# CONFIG_CORE_BENCH_CRASH is not set\n')
        self.calls = []
        self.enabled = False
        self.xip = False
        self.debug = False
        for name, value in [('FIRMWARE', self.firmware), ('OUT', self.root / 'logs')]:
            patch = mock.patch.object(bench_fw, name, value)
            patch.start()
            self.addCleanup(patch.stop)
        self.lock_path = self.root / 'hil' / 'bench.lock'
        environ = mock.patch.dict('os.environ', {'DRIVELINK_BENCH_LOCK': str(self.lock_path)})
        environ.start()
        self.addCleanup(environ.stop)
        self.lock = bench_fw.bench_lock_module()

    def run_step(self, name, step, log, verbose):
        self.calls.append(step)
        if step.title == 'build':
            build = step.argv[step.argv.index('-B') + 1]
            header = self.firmware / build / 'config' / 'sdkconfig.h'
            header.parent.mkdir(parents=True, exist_ok=True)
            content = '#define CONFIG_CORE_BENCH_CRASH 1\n' if self.enabled else '/* #undef CONFIG_CORE_BENCH_CRASH */\n'
            content += ''.join(f'#define CONFIG_{x} 1\n' for x in (
                'PARTITION_TABLE_CUSTOM', 'BOOTLOADER_APP_ROLLBACK_ENABLE', 'ESPTOOLPY_FLASHSIZE_16MB',
                'USJ_ENABLE_USB_SERIAL_JTAG'))
            content += '#define CONFIG_PARTITION_TABLE_CUSTOM_FILENAME "partitions.csv"\n'
            content += ('#define CONFIG_HEAP_POISONING_COMPREHENSIVE 1\n' if self.debug
                        else '#define CONFIG_FREERTOS_WATCHPOINT_END_OF_STACK 1\n')
            if self.xip:
                content += ''.join(f'#define CONFIG_{x} 1\n' for x in (
                    'SPIRAM_XIP_FROM_PSRAM', 'SPIRAM_FETCH_INSTRUCTIONS', 'SPIRAM_RODATA'))
            header.write_text(content)

    def run_main(self, *args):
        with mock.patch.object(toolchains, 'idf_env', return_value={'IDF_PATH': 'idf'}), \
                mock.patch.object(runner, 'run_step', side_effect=self.run_step), \
                contextlib.redirect_stdout(io.StringIO()):
            return bench_fw.main(args)

    def test_bench_uses_only_isolated_config_and_build(self):
        self.enabled = True
        before = self.normal_config.read_bytes()
        self.assertEqual(self.run_main('bench'), 0)
        self.assertEqual([s.title for s in self.calls], ['build', 'flash'])
        for step in self.calls:
            self.assertEqual(step.cwd, self.firmware)
            self.assertIn('SDKCONFIG=build_bench/sdkconfig', step.argv)
            self.assertIn('SDKCONFIG_DEFAULTS=sdkconfig.defaults;sdkconfig.bench', step.argv)
        self.assertEqual(self.normal_config.read_bytes(), before)
        self.assertIn('COM3', self.calls[-1].argv)

    def test_manual_flash_holds_the_bench_lock_and_respects_owners(self):
        seen = []
        original = self.run_step

        def record(name, step, log, verbose):
            if step.title == 'flash':
                seen.append(self.lock.read_lock(self.lock_path))
            return original(name, step, log, verbose)

        self.run_step = record
        self.assertEqual(self.run_main('normal'), 0)
        self.assertEqual(seen[0].command, 'bench_fw.py normal')
        self.assertFalse(self.lock_path.exists())
        self.calls.clear()
        with self.lock.BenchLock(self.lock_path, command='hil.py run', pid_alive=lambda _pid: True):
            with mock.patch.object(self.lock, '_pid_alive', return_value=True), \
                    mock.patch.object(self.lock.os, 'getpid', return_value=-5):
                self.assertEqual(self.run_main('normal'), 1)
        self.assertEqual(self.calls, [])

    def test_pending_recovery_blocks_bench_but_not_the_normal_restore(self):
        self.lock_path.parent.mkdir(parents=True)
        record = self.lock.recovery_path(self.lock_path)
        record.write_text('{}', encoding='utf-8')
        self.enabled = True
        self.assertEqual(self.run_main('bench'), 1)
        self.assertEqual(self.calls, [])
        self.enabled = False
        self.assertEqual(self.run_main('normal'), 0)
        self.assertEqual([s.title for s in self.calls], ['build', 'flash'])
        self.assertTrue(record.exists())

    def test_normal_reconfigures_before_check_and_flash(self):
        self.assertEqual(self.run_main('normal', '--port', 'COM9'), 0)
        self.assertEqual([s.title for s in self.calls], ['build', 'flash'])
        self.assertEqual(self.calls[0].argv[-2:], ['reconfigure', 'build'])
        self.assertIn('SDKCONFIG=sdkconfig', self.calls[0].argv)
        self.assertIn('COM9', self.calls[-1].argv)

    def test_normal_never_flashes_bench_enabled_firmware(self):
        self.enabled = True
        self.assertEqual(self.run_main('normal'), 1)
        self.assertEqual([s.title for s in self.calls], ['build'])

    def test_bench_never_flashes_without_bench_enabled(self):
        self.assertEqual(self.run_main('bench'), 1)
        self.assertEqual([s.title for s in self.calls], ['build'])

    def test_missing_header_fails_before_flash(self):
        self.run_step = lambda *args, **kwargs: None
        self.assertEqual(self.run_main('normal'), 1)

    def test_xip_is_isolated_and_normal_rejects_xip(self):
        self.xip = True
        before = self.normal_config.read_bytes()
        self.assertEqual(self.run_main('xip'), 0)
        self.assertIn('SDKCONFIG=build_xip/sdkconfig', self.calls[0].argv)
        self.assertEqual(self.normal_config.read_bytes(), before)
        self.calls.clear()
        self.assertEqual(self.run_main('normal'), 1)
        self.assertEqual([s.title for s in self.calls], ['build'])

    def test_xip_refuses_missing_xip_or_bench_enabled(self):
        self.assertEqual(self.run_main('xip'), 1)
        self.xip = self.enabled = True
        self.assertEqual(self.run_main('xip'), 1)

    def test_debug_is_isolated_and_other_modes_reject_it(self):
        self.debug = True
        before = self.normal_config.read_bytes()
        self.assertEqual(self.run_main('debug'), 0)
        self.assertEqual([s.title for s in self.calls], ['build', 'flash'])
        for step in self.calls:
            self.assertIn('SDKCONFIG=build_debug/sdkconfig', step.argv)
            self.assertIn('SDKCONFIG_DEFAULTS=sdkconfig.defaults;sdkconfig.debug', step.argv)
        self.assertEqual(self.normal_config.read_bytes(), before)
        self.calls.clear()
        self.assertEqual(self.run_main('normal'), 1)
        self.assertEqual([s.title for s in self.calls], ['build'])

    def test_debug_refuses_missing_debug_or_bench_enabled(self):
        self.assertEqual(self.run_main('debug'), 1)
        self.debug = self.enabled = True
        self.assertEqual(self.run_main('debug'), 1)
        self.assertNotIn('flash', [s.title for s in self.calls])

    def test_build_failure_does_not_flash(self):
        def fail(name, step, log, verbose):
            self.calls.append(step)
            raise config.Failed('build failed')
        self.run_step = fail
        self.assertEqual(self.run_main('normal'), 1)
        self.assertEqual([s.title for s in self.calls], ['build'])

    def test_ota_candidate_is_isolated_and_never_flashes(self):
        before = self.normal_config.read_bytes()
        self.assertEqual(self.run_main('ota-image'), 0)
        self.assertEqual([s.title for s in self.calls], ['build'])
        self.assertIn('PROJECT_VER=f9-candidate', self.calls[0].argv)
        self.assertIn('SDKCONFIG=build_ota/sdkconfig', self.calls[0].argv)
        self.assertEqual(self.normal_config.read_bytes(), before)

    def test_rollback_guard_fails_before_flash(self):
        original = self.run_step
        def missing_rollback(*args, **kwargs):
            original(*args, **kwargs)
            header = self.firmware / 'build' / 'config' / 'sdkconfig.h'
            header.write_text(header.read_text().replace('#define CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE 1', ''))
        self.run_step = missing_rollback
        self.assertEqual(self.run_main('normal'), 1)
        self.assertEqual([s.title for s in self.calls], ['build'])

    def test_dry_runs_and_help_never_export_idf_or_run_commands(self):
        with mock.patch.object(toolchains, 'idf_env') as export, \
                mock.patch.object(runner, 'run_step') as run, \
                contextlib.redirect_stdout(io.StringIO()):
            for mode in ('bench', 'normal', 'xip', 'debug', 'ota-image'):
                self.assertEqual(bench_fw.main([mode, '--dry-run']), 0)
            with self.assertRaises(SystemExit) as caught:
                bench_fw.main(['--help'])
            self.assertEqual(caught.exception.code, 0)
        export.assert_not_called()
        run.assert_not_called()
        self.assertFalse(bench_fw.OUT.exists())


class H723BenchTest(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.root = Path(folder.name)
        self.h723 = self.root / 'h723'
        self.h723.mkdir()
        (self.h723 / 'memory_map.json').write_text(
            '{"flash_sector_bytes":131072,'
            '"flash":{"loader":{"origin":"0x08000000","size_bytes":131072},'
            '"app":{"origin":"0x08020000","size_bytes":917504}}}\n',
            encoding='utf-8',
        )
        self.prog = self.root / 'STM32_Programmer_CLI.exe'
        self.prog.write_text('stub', encoding='utf-8')
        self.s3_lock = self.root / 'hil' / 'bench.lock'
        self.h723_lock = self.root / 'hil' / 'bench-h723.lock'
        self.calls = []
        for name, value in [('H723_FIRMWARE', self.h723), ('OUT', self.root / 'logs')]:
            patch = mock.patch.object(bench_fw, name, value)
            patch.start()
            self.addCleanup(patch.stop)
        environ = mock.patch.dict('os.environ', {
            'DRIVELINK_BENCH_LOCK': str(self.s3_lock),
            'DRIVELINK_H723_BENCH_LOCK': str(self.h723_lock),
            'DRIVELINK_STM32_PROGRAMMER_CLI': str(self.prog),
        })
        environ.start()
        self.addCleanup(environ.stop)
        self.lock = bench_fw.bench_lock_module()

    def fake_run_step(self, name, step, log, verbose):
        self.calls.append(step)
        if step.title == 'build':
            bdir = self.h723 / 'build'
            bdir.mkdir(parents=True, exist_ok=True)
            (bdir / 'drivelink_h723_loader.bin').write_bytes(b'\x00' * 256)
            (bdir / 'drivelink_h723_app.bin').write_bytes(b'\x00' * 512)

    def run_h723(self, *args):
        buf = io.StringIO()
        with mock.patch.object(toolchains, 'arm_toolchain_env', return_value={'PATH': ''}), \
                mock.patch.object(runner, 'run_step', side_effect=self.fake_run_step), \
                contextlib.redirect_stdout(buf):
            rc = bench_fw.main(['h723', *args])
        return rc, buf.getvalue()

    def test_h723_lock_is_separate_from_s3_and_allows_concurrent_s3_lock(self):
        with mock.patch.dict('os.environ', {}, clear=False) as env:
            env.pop('DRIVELINK_H723_BENCH_LOCK', None)
            self.assertNotEqual(bench_fw.h723_lock_path(), self.s3_lock)
            self.assertEqual(bench_fw.h723_lock_path().name, 'bench-h723.lock')

        with self.lock.BenchLock(self.s3_lock, command='hil.py run', pid_alive=lambda _pid: True):
            with mock.patch.object(self.lock, '_pid_alive', return_value=True), \
                    mock.patch.object(self.lock.os, 'getpid', return_value=-5):
                rc, _ = self.run_h723()
                self.assertEqual(rc, 0)
        self.assertEqual([s.title for s in self.calls], ['configure', 'build', 'flash'])

    def test_h723_full_flash_uses_memory_map_and_start_by_default(self):
        rc, _ = self.run_h723('--erase', '--port', 'USB2')
        self.assertEqual(rc, 0)
        argv = self.calls[-1].argv
        self.assertEqual(argv[:5], [str(self.prog), '-c', 'port=USB2', '-e', 'all'])
        self.assertIn('0x08000000', argv)
        self.assertIn('0x08020000', argv)
        self.assertEqual(argv[-2:], ['-s', '0x08000000'])

    def test_h723_loader_only_no_start_prompts_nrst_and_skips_app(self):
        rc, out = self.run_h723('--loader-only', '--no-start')
        self.assertEqual(rc, 0)
        argv = self.calls[-1].argv
        self.assertIn('0x08000000', argv)
        self.assertNotIn('0x08020000', argv)
        self.assertNotIn('-s', argv)
        self.assertIn('NRST', out)

    def test_h723_app_only_and_read_option_bytes(self):
        rc, _ = self.run_h723('--app-only', '--no-build')
        self.assertEqual(rc, 1)  # binary missing before build

        self.calls.clear()
        rc, _ = self.run_h723('--read-option-bytes')
        self.assertEqual(rc, 0)
        self.assertEqual([s.title for s in self.calls], ['read-ob'])
        self.assertEqual(self.calls[0].argv, [str(self.prog), '-c', 'port=USB1', '-ob', 'displ'])

    def test_h723_dry_run_never_runs_commands_or_writes_logs(self):
        with mock.patch.object(toolchains, 'arm_toolchain_env') as env, \
                mock.patch.object(runner, 'run_step') as run, \
                contextlib.redirect_stdout(io.StringIO()):
            self.assertEqual(bench_fw.main(['h723', '--dry-run']), 0)
        env.assert_not_called()
        run.assert_not_called()
        self.assertFalse(bench_fw.OUT.exists())

    def test_h723_erase_is_scoped_and_rejects_unsafe_combinations(self):
        rc, _ = self.run_h723('--loader-only', '--erase')
        self.assertEqual(rc, 0)
        argv = self.calls[-1].argv
        self.assertEqual(argv[:5], [str(self.prog), '-c', 'port=USB1', '-e', '0'])
        self.assertNotIn('all', argv)

        self.calls.clear()
        rc, _ = self.run_h723('--app-only', '--erase')
        self.assertEqual(rc, 0)
        argv = self.calls[-1].argv
        self.assertEqual(argv[:6], [str(self.prog), '-c', 'port=USB1', '-e', '[1', '7]'])
        self.assertNotIn('all', argv)

        self.calls.clear()
        rc, _ = self.run_h723('--loader-only', '--erase-all', '--start')
        self.assertEqual(rc, 0)
        argv = self.calls[-1].argv
        self.assertEqual(argv[:5], [str(self.prog), '-c', 'port=USB1', '-e', 'all'])
        self.assertIn('0x08000000', argv)
        self.assertNotIn('0x08020000', argv)

        self.calls.clear()
        rc, out = self.run_h723('--app-only', '--erase-all')
        self.assertEqual(rc, 1)
        self.assertEqual(self.calls, [])
        self.assertIn('--erase-all', out)

        rc, _ = self.run_h723('--read-option-bytes', '--erase')
        self.assertEqual(rc, 1)
        rc, _ = self.run_h723('--read-option-bytes', '--erase-all')
        self.assertEqual(rc, 1)
        self.assertEqual(self.calls, [])

    def test_h723_binary_zero_and_oversized_messages(self):
        bdir = self.h723 / 'build'
        bdir.mkdir(parents=True, exist_ok=True)
        (bdir / 'drivelink_h723_loader.bin').write_bytes(b'')
        (bdir / 'drivelink_h723_app.bin').write_bytes(b'\x00' * 512)
        rc, _ = self.run_h723('--no-build')
        self.assertEqual(rc, 1)
        log_text = (self.root / 'logs' / 'h723.log').read_text(encoding='utf-8')
        self.assertIn('empty (0 bytes)', log_text)

        (bdir / 'drivelink_h723_loader.bin').write_bytes(b'\x00' * 131073)
        rc, _ = self.run_h723('--no-build')
        self.assertEqual(rc, 1)
        log_text = (self.root / 'logs' / 'h723.log').read_text(encoding='utf-8')
        self.assertIn('exceeds', log_text)

    def test_h723_startup_injection_uses_separate_app_build(self):
        rc, message = self.run_h723('--startup-test', 'fault', '--dry-run')
        self.assertEqual(rc, 1)
        self.assertIn('--app-only', message)
        for mode in ('fault', 'hang'):
            with self.subTest(mode=mode):
                rc, message = self.run_h723('--app-only', '--startup-test', mode, '--dry-run')
                self.assertEqual(rc, 0)
                self.assertIn(f'startup-{mode}', message)
                self.assertIn(f'-DDRIVELINK_H723_BENCH_STARTUP={mode}', message)
        rc, message = self.run_h723('--app-only', '--dry-run')
        self.assertEqual(rc, 0)
        self.assertIn('-DDRIVELINK_H723_BENCH_STARTUP=off', message)

    def test_find_stm32_programmer_has_no_developer_local_fallback(self):
        with mock.patch.dict('os.environ', {}, clear=True), \
                mock.patch.object(bench_fw.shutil, 'which', return_value=None), \
                mock.patch.object(bench_fw.Path, 'exists', return_value=True) as exists_mock:
            # With empty ProgramFiles and no PATH/env, non-POSIX still checks nothing local.
            with mock.patch.object(bench_fw.os, 'name', 'nt'):
                with self.assertRaises(config.Unavailable):
                    bench_fw.find_stm32_programmer()
        exists_mock.assert_not_called()


if __name__ == '__main__':
    unittest.main()
