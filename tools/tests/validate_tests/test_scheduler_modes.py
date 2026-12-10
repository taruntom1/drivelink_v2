"""Tests for step kinds, check DAG invariants, and concurrency modes (serial, builds, full)."""
import json
import os
from pathlib import Path
import sys
import threading
import unittest
from unittest import mock

from ._helpers import Output, REAL_RUN_STEP, SchedulerHarnessMixin
from validation import checks, cli, config, plans, runner, state, toolchains


class SchedulerModesTest(SchedulerHarnessMixin, unittest.TestCase):
    """Fake-step scheduler tests for step kinds, real CHECKS wiring, and concurrency modes."""

    def test_step_kind_defaults_to_test_and_validates(self):
        self.assertEqual(config.Step('s', ['x']).kind, 'test')
        self.assertEqual(config.Step('s', ['x'], kind='build').kind, 'build')
        with self.assertRaises(ValueError):
            config.Step('s', ['x'], kind='invalid')

    def test_real_checks_after_locks_and_step_kinds(self):
        by_name = {c.name: c for c in checks.CHECKS}
        self.assertEqual(by_name['apt-repo'].after, ('deb',))
        self.assertEqual(by_name['ros-deb-install'].after, ('deb', 'ros-deb'))
        self.assertIn('firmware/targets/esp32s3/build', by_name['fw-s3'].locks)
        self.assertIn('firmware/targets/esp32s3/build', by_name['fw-s3-package'].locks)
        for linux_check in ('host-linux', 'agent', 'deb', 'ros'):
            self.assertIn('linux-deps', by_name[linux_check].locks)
        self.assertIn('docker-ros-jazzy', by_name['ros-jazzy'].locks)
        self.assertIn('docker-ros-jazzy', by_name['ros-deb-install'].locks)

        # Dependency graph in CHECKS must reference valid checks and be acyclic.
        visiting, visited = set(), set()

        def visit(name):
            if name in visited:
                return
            self.assertNotIn(name, visiting)
            visiting.add(name)
            for dep in by_name[name].after:
                self.assertIn(dep, by_name)
                visit(dep)
            visiting.remove(name)
            visited.add(name)

        for check in checks.CHECKS:
            visit(check.name)

        with mock.patch.object(toolchains, 'need_yaml'), \
                mock.patch.object(toolchains, 'need'), \
                mock.patch.object(toolchains, 'need_docker'), \
                mock.patch.object(config, 'WINDOWS', False), \
                mock.patch.object(config, 'CI', False), \
                mock.patch.object(toolchains, 'linux_probe', return_value=None), \
                mock.patch.object(toolchains, 'find_ccache', return_value=None), \
                mock.patch.object(toolchains, 'idf_env', return_value={'IDF_PATH': '/idf'}), \
                mock.patch.object(plans, 'fw_version_matches', return_value=True), \
                mock.patch.object(Path, 'is_dir', return_value=True), \
                mock.patch.dict(sys.modules, {'package_linux': mock.Mock(
                    os_release=mock.Mock(return_value=('ubuntu', '26.04')),
                    gui_supported=mock.Mock(return_value=True))}), \
                mock.patch.dict(sys.modules, {'version': mock.Mock(full=mock.Mock(return_value='0.3.2'))}):
            self.assertTrue(all(s.kind == 'test' for s in plans.plan_gen('4')))
            self.assertEqual([s.kind for s in plans.plan_native('4')], ['build', 'build', 'test'])
            self.assertEqual([s.kind for s in plans.plan_host('linux', 'linux', '4')],
                             ['build', 'build', 'test', 'test', 'test'])
            self.assertEqual([s.kind for s in plans.plan_agent('4')], ['build', 'build', 'test'])
            self.assertEqual([s.kind for s in plans.plan_deb('4')], ['build', 'test', 'build'])
            self.assertEqual([s.kind for s in plans.plan_apt_repo('4')], ['build', 'test'])
            self.assertEqual([s.kind for s in plans.plan_ros('4')], ['build', 'build', 'test'])
            self.assertEqual([s.kind for s in plans.plan_ros_jazzy('4')],
                             ['build', 'build', 'build', 'test'])
            self.assertEqual([s.kind for s in plans.plan_ros_deb('4')],
                             ['build', 'build', 'build', 'build'])
            self.assertEqual([s.kind for s in plans.plan_ros_deb_install('4')],
                             ['build', 'test', 'build', 'build', 'test', 'test'])
            self.assertEqual([s.kind for s in plans.idf_build('firmware/targets/esp32s3')('4')], ['build'])
            self.assertEqual([s.kind for s in plans.plan_fw_package('4')], ['build', 'build'])
            self.assertEqual([s.kind for s in plans.plan_guide('4')], ['test', 'build', 'test'])

        with mock.patch.object(config, 'WINDOWS', True), \
                mock.patch.object(plans, 'plan_host_win'), \
                mock.patch.object(plans.shutil, 'which', return_value='C:/ISCC.exe'), \
                mock.patch.object(toolchains, 'find_ccache', return_value=None), \
                mock.patch.dict(os.environ, {'PATH': ''}, clear=True):
            self.assertEqual([s.kind for s in plans.plan_installer('4')], ['build', 'test', 'build'])

        with mock.patch.object(config, 'CI', True), \
                mock.patch.object(toolchains, 'need_docker'):
            self.assertEqual([s.kind for s in plans.plan_ros_deb('4')], ['build'])
            self.assertEqual([s.kind for s in plans.plan_ros_deb_install('4')], ['test'])

    def test_builds_mode_overlaps_builds_up_to_max_and_never_overlaps_tests(self):
        fake_checks = [
            config.Check(name, '', lambda _jobs, n=name: [
                self.py_step('build', "import time; time.sleep(0.05)", kind='build'),
                self.py_step('test', "import time; time.sleep(0.05)", kind='test'),
            ])
            for name in ('a', 'b', 'c')
        ]
        lock = threading.Lock()
        build_barrier = threading.Barrier(2, timeout=5)
        stdout = Output()
        active = {'build': 0, 'test': 0}
        peaks = {'build': 0, 'test': 0}
        entered_builds = 0

        def counting_run_step(name, step, log, verbose, *, line_prefix=None, console_lock=None):
            nonlocal entered_builds
            wait = False
            with lock:
                active[step.kind] += 1
                peaks[step.kind] = max(peaks[step.kind], active[step.kind])
                if step.kind == 'build' and entered_builds < 2:
                    entered_builds += 1
                    wait = True
            try:
                if wait:
                    build_barrier.wait()
                return REAL_RUN_STEP(name, step, log, verbose, line_prefix=line_prefix, console_lock=console_lock)
            finally:
                with lock:
                    active[step.kind] -= 1

        with mock.patch.object(config, 'ROOT', self.root), \
                mock.patch.object(config, 'OUT', self.out), \
                mock.patch.object(config, 'WINDOWS', False), \
                mock.patch.object(config, 'GROUPS', False), \
                mock.patch.object(config, 'CI', False), \
                mock.patch.object(checks, 'CHECKS', fake_checks), \
                mock.patch.object(state, 'revision', return_value='ccccccc'), \
                mock.patch.object(state, 'source_snapshot', return_value=dict(self.source)), \
                mock.patch.object(state, 'shared_passes_path', return_value=self.shared_passes), \
                mock.patch.object(state, 'fingerprint', side_effect=lambda c: f'fp-{c.name}'), \
                mock.patch.object(runner, 'run_step', side_effect=counting_run_step), \
                mock.patch('sys.stdout', stdout):
            code = cli.main(['full', '--concurrency', 'builds', '--max-builds', '2'])

        self.assertEqual(code, 0)
        self.assertEqual(peaks['build'], 2)
        self.assertEqual(peaks['test'], 1)
        report = json.loads((self.out / 'summary.json').read_text(encoding='utf-8'))
        self.assertEqual(report['concurrency'], 'builds')
        self.assert_no_test_overlaps(self, report)

    def test_full_mode_overlaps_tests_while_capping_builds(self):
        fake_checks = [
            config.Check(name, '', lambda _jobs: [
                self.py_step('build', kind='build'),
                self.py_step('test', kind='test'),
            ])
            for name in ('a', 'b', 'c')
        ]
        lock = threading.Lock()
        active = {'build': 0, 'test': 0}
        peaks = {'build': 0, 'test': 0}
        entered_test = 0
        test_barrier = threading.Barrier(2, timeout=5)

        def counting_run_step(name, step, log, verbose, *, line_prefix=None, console_lock=None):
            nonlocal entered_test
            wait = False
            with lock:
                active[step.kind] += 1
                peaks[step.kind] = max(peaks[step.kind], active[step.kind])
                if step.kind == 'test' and entered_test < 2:
                    entered_test += 1
                    wait = True
            try:
                if wait:
                    test_barrier.wait()
                return REAL_RUN_STEP(name, step, log, verbose, line_prefix=line_prefix, console_lock=console_lock)
            finally:
                with lock:
                    active[step.kind] -= 1

        with mock.patch.object(config, 'ROOT', self.root), \
                mock.patch.object(config, 'OUT', self.out), \
                mock.patch.object(config, 'WINDOWS', False), \
                mock.patch.object(config, 'GROUPS', False), \
                mock.patch.object(config, 'CI', False), \
                mock.patch.object(checks, 'CHECKS', fake_checks), \
                mock.patch.object(state, 'revision', return_value='ccccccc'), \
                mock.patch.object(state, 'source_snapshot', return_value=dict(self.source)), \
                mock.patch.object(state, 'shared_passes_path', return_value=self.shared_passes), \
                mock.patch.object(state, 'fingerprint', side_effect=lambda c: f'fp-{c.name}'), \
                mock.patch.object(runner, 'run_step', side_effect=counting_run_step), \
                mock.patch('sys.stdout', Output()):
            code = cli.main(['full', '--concurrency', 'full', '--max-builds', '2'])

        self.assertEqual(code, 0)
        self.assertLessEqual(peaks['build'], 2)
        self.assertGreaterEqual(peaks['test'], 2)
        report = json.loads((self.out / 'summary.json').read_text(encoding='utf-8'))
        self.assertEqual(report['concurrency'], 'full')

    def test_serial_mode_never_overlaps_and_keeps_order(self):
        fake_checks = [
            config.Check(name, '', lambda _jobs: [
                self.py_step('build', kind='build'),
                self.py_step('test', kind='test'),
            ])
            for name in ('first', 'second', 'third')
        ]
        lock = threading.Lock()
        active = 0
        peak = 0
        seen = []

        def counting_run_step(name, step, log, verbose, *, line_prefix=None, console_lock=None):
            nonlocal active, peak
            with lock:
                active += 1
                peak = max(peak, active)
                seen.append((name, step.title))
            try:
                return REAL_RUN_STEP(name, step, log, verbose, line_prefix=line_prefix, console_lock=console_lock)
            finally:
                with lock:
                    active -= 1

        with mock.patch.object(config, 'ROOT', self.root), \
                mock.patch.object(config, 'OUT', self.out), \
                mock.patch.object(config, 'WINDOWS', False), \
                mock.patch.object(config, 'GROUPS', False), \
                mock.patch.object(config, 'CI', False), \
                mock.patch.object(checks, 'CHECKS', fake_checks), \
                mock.patch.object(state, 'revision', return_value='ccccccc'), \
                mock.patch.object(state, 'source_snapshot', return_value=dict(self.source)), \
                mock.patch.object(state, 'shared_passes_path', return_value=self.shared_passes), \
                mock.patch.object(state, 'fingerprint', side_effect=lambda c: f'fp-{c.name}'), \
                mock.patch.object(runner, 'run_step', side_effect=counting_run_step), \
                mock.patch('sys.stdout', Output()):
            code = cli.main(['full', '--concurrency', 'serial'])

        self.assertEqual(code, 0)
        self.assertEqual(peak, 1)
        self.assertEqual(seen, [
            ('first', 'build'), ('first', 'test'),
            ('second', 'build'), ('second', 'test'),
            ('third', 'build'), ('third', 'test'),
        ])

    def test_ci_defaults_to_serial_and_cli_overrides_work(self):
        fake_checks = [config.Check('gen', '', lambda _j: [self.py_step('s')])]
        with mock.patch.object(config, 'CI', False):
            self.assertEqual(config.default_concurrency(), 'builds')
        with mock.patch.object(config, 'CI', True):
            self.assertEqual(config.default_concurrency(), 'serial')

        _, rep_ci, _, _ = self.run_scheduler(fake_checks, ['full'], ci=True)
        self.assertEqual(rep_ci['concurrency'], 'serial')
        self.assertEqual(rep_ci['checks'][0]['concurrency'], 'serial')

        _, rep_override, _, _ = self.run_scheduler(fake_checks, ['full', '--concurrency', 'full', '--force'], ci=True)
        self.assertEqual(rep_override['concurrency'], 'full')
        self.assertEqual(rep_override['checks'][0]['concurrency'], 'full')

        with mock.patch('sys.stderr', Output()), self.assertRaises(SystemExit):
            self.run_scheduler(fake_checks, ['full', '--max-builds', '0'])
