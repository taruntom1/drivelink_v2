"""Tests for scheduler dependencies, locks, fail-fast, ordering, and error handling."""
import json
import os
import threading
import unittest
from unittest import mock

from ._helpers import Output, REAL_RUN_STEP, SchedulerHarnessMixin
from validation import checks, cli, config, runner, scheduler, state


class SchedulerDepsTest(SchedulerHarnessMixin, unittest.TestCase):
    """Fake-step scheduler tests for after, locks, fail-fast, output order, and locking."""

    def test_after_rules_and_unselected_or_reused_dependencies(self):
        fake_checks = [
            config.Check('deb', '', lambda _j: [self.py_step('pkg', "import time; time.sleep(0.05)", kind='build')]),
            config.Check('ros-deb', '', lambda _j: [self.py_step('bloom', "import time; time.sleep(0.05)", kind='build')]),
            config.Check('apt-repo', '', lambda _j: [self.py_step('repo', kind='build')], after=('deb',)),
            config.Check('ros-deb-install', '', lambda _j: [self.py_step('inst', kind='build')],
                         after=('deb', 'ros-deb')),
        ]
        code, report, _, _ = self.run_scheduler(fake_checks, ['full', '--concurrency', 'builds', '--max-builds', '4'])
        self.assertEqual(code, 0)
        by_name = {r['name']: r for r in report['checks']}
        self.assertGreaterEqual(by_name['apt-repo']['execution']['started_at'],
                                by_name['deb']['execution']['finished_at'])
        self.assertGreaterEqual(by_name['ros-deb-install']['execution']['started_at'],
                                by_name['deb']['execution']['finished_at'])
        self.assertGreaterEqual(by_name['ros-deb-install']['execution']['started_at'],
                                by_name['ros-deb']['execution']['finished_at'])

        # Unselected dependencies do not block --only apt-repo.
        code_only, rep_only, _, _ = self.run_scheduler(
            fake_checks, ['--only', 'apt-repo', '--force', '--concurrency', 'builds'])
        self.assertEqual(code_only, 0)
        self.assertEqual({r['name']: r['status'] for r in rep_only['checks']}['apt-repo'], 'passed')

        # Reused dependencies do not block a changed downstream check.
        code_reused, rep_reused, _, _ = self.run_scheduler(
            fake_checks, ['--only', 'deb', 'apt-repo', '--concurrency', 'builds'],
            fingerprint_fn=lambda c: 'fp-deb' if c.name == 'deb' else 'fp-apt-v2',
        )
        self.assertEqual(code_reused, 0)
        statuses = {r['name']: r['status'] for r in rep_reused['checks']}
        self.assertEqual(statuses['deb'], 'reused')
        self.assertEqual(statuses['apt-repo'], 'passed')

        # Cyclic dependencies raise RuntimeError instead of hanging.
        cyclic = [
            config.Check('x', '', lambda _j: [self.py_step('s', kind='build')], after=('y',)),
            config.Check('y', '', lambda _j: [self.py_step('s', kind='build')], after=('x',)),
        ]
        with self.assertRaises(RuntimeError):
            self.run_scheduler(cyclic, ['full', '--force', '--concurrency', 'builds'])

    def test_locks_serialize_shared_resources_while_allowing_unrelated_overlap(self):
        fake_checks = [
            config.Check('fw-s3', '', lambda _j: [self.py_step('idf', "import time; time.sleep(0.05)", kind='build')],
                         locks=('firmware/targets/esp32s3/build',)),
            config.Check('fw-s3-hil-app', '', lambda _j: [self.py_step('idf', kind='build')]),
            config.Check('fw-s3-package', '', lambda _j: [self.py_step('idf', kind='build')],
                         locks=('firmware/targets/esp32s3/build',)),
        ]
        lock = threading.Lock()
        active_locked = 0
        peak_locked = 0
        overlap_barrier = threading.Barrier(2, timeout=5)
        paired = {'done': False}

        def counting_run_step(name, step, log, verbose, *, line_prefix=None, console_lock=None):
            nonlocal active_locked, peak_locked
            is_locked = name in ('fw-s3', 'fw-s3-package')
            wait = False
            with lock:
                if is_locked:
                    active_locked += 1
                    peak_locked = max(peak_locked, active_locked)
                if name in ('fw-s3', 'fw-s3-hil-app') and not paired['done']:
                    wait = True
            try:
                if wait:
                    overlap_barrier.wait()
                    with lock:
                        paired['done'] = True
                return REAL_RUN_STEP(name, step, log, verbose, line_prefix=line_prefix, console_lock=console_lock)
            finally:
                if is_locked:
                    with lock:
                        active_locked -= 1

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
            code = cli.main(['full', '--concurrency', 'builds', '--max-builds', '3'])

        self.assertEqual(code, 0)
        self.assertEqual(peak_locked, 1)
        self.assertTrue(paired['done'])

    def test_fail_fast_in_builds_cancels_unstarted_and_lets_running_step_finish(self):
        fake_checks = [
            config.Check('a', '', lambda _j: [self.py_step('s', 'import sys; sys.exit(2)', kind='build')]),
            config.Check('b', '', lambda _j: [self.py_step('s', 'import time; time.sleep(0.15)', kind='build')]),
            config.Check('c', '', lambda _j: [self.py_step('s', 'pass', kind='build')]),
        ]
        started_ab = threading.Barrier(2, timeout=5)

        def sync_run_step(name, step, log, verbose, *, line_prefix=None, console_lock=None):
            if name in ('a', 'b'):
                started_ab.wait()
            return REAL_RUN_STEP(name, step, log, verbose, line_prefix=line_prefix, console_lock=console_lock)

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
                mock.patch.object(runner, 'run_step', side_effect=sync_run_step), \
                mock.patch('sys.stdout', Output()):
            code = cli.main(['full', '--concurrency', 'builds', '--max-builds', '2', '--fail-fast'])

        self.assertEqual(code, 1)
        report = json.loads((self.out / 'summary.json').read_text(encoding='utf-8'))
        by_name = {r['name']: r for r in report['checks']}
        self.assertEqual(by_name['a']['status'], 'failed')
        self.assertEqual(by_name['b']['status'], 'passed')
        self.assertEqual(by_name['c']['status'], 'skipped_after_failure')
        self.assertIsNone(by_name['c']['steps'])
        self.assertIsNone(by_name['c']['log_path'])
        self.assertIsNone(by_name['c']['execution'])
        self.assertIsNone(by_name['c']['duration_seconds'])

    def test_output_order_and_verbose_prefixes_with_clean_per_check_logs(self):
        fast_done = threading.Event()
        fake_checks = [
            config.Check('slow', '', lambda _j: [self.py_step('s', "print('slow line')", kind='build')]),
            config.Check('fast', '', lambda _j: [self.py_step('s', "print('fast line')", kind='build')]),
        ]

        def ordered_run_step(name, step, log, verbose, *, line_prefix=None, console_lock=None):
            if name == 'slow':
                self.assertTrue(fast_done.wait(timeout=5))
            try:
                return REAL_RUN_STEP(name, step, log, verbose, line_prefix=line_prefix, console_lock=console_lock)
            finally:
                if name == 'fast':
                    fast_done.set()

        stdout = Output()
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
                mock.patch.object(runner, 'run_step', side_effect=ordered_run_step), \
                mock.patch('sys.stdout', stdout):
            code = cli.main(['full', '--concurrency', 'builds', '--max-builds', '2', '-v'])

        self.assertEqual(code, 0)
        out_text = stdout.getvalue()
        self.assertLess(out_text.index('  fast        pass'), out_text.index('  slow        pass'))
        self.assertIn('[slow] slow line', out_text)
        self.assertIn('[fast] fast line', out_text)

        slow_log = (self.out / 'slow.log').read_text(encoding='utf-8')
        fast_log = (self.out / 'fast.log').read_text(encoding='utf-8')
        self.assertIn('slow line', slow_log)
        self.assertNotIn('[slow]', slow_log)
        self.assertIn('fast line', fast_log)
        self.assertNotIn('[fast]', fast_log)

        summary_txt = (self.out / 'summary.txt').read_text(encoding='utf-8')
        self.assertLess(summary_txt.index('  slow        pass'), summary_txt.index('  fast        pass'))
        report = json.loads((self.out / 'summary.json').read_text(encoding='utf-8'))
        self.assertEqual([r['name'] for r in report['checks']], ['slow', 'fast'])

    def test_concurrent_state_passes_and_report_writes_preserve_all_checks(self):
        names = [f'c{i}' for i in range(6)]
        fake_checks = [config.Check(n, '', lambda _j, name=n: [self.py_step('s', f"print('{name}')")]) for n in names]
        code, report, _, summary_txt = self.run_scheduler(
            fake_checks, ['full', '--concurrency', 'full', '--max-builds', '4'])
        self.assertEqual(code, 0)
        self.assertEqual([r['name'] for r in report['checks']], names)
        self.assertTrue(all(r['status'] == 'passed' for r in report['checks']))
        wt_state = json.loads((self.out / 'state.json').read_text(encoding='utf-8'))
        self.assertEqual(set(wt_state), set(names))
        passes = json.loads(self.shared_passes.read_text(encoding='utf-8'))['passes']
        self.assertEqual(set(passes), set(names))
        for name in names:
            self.assertIn(f'  {name:<11} pass', summary_txt)

    def test_worker_non_failed_exception_releases_slot_and_reports_failure(self):
        fake_checks = [
            config.Check('boom', '', lambda _j: [self.py_step('s', kind='build')]),
            config.Check('after_boom', '', lambda _j: [self.py_step('s', kind='build')]),
        ]

        def flaky_run_step(name, step, log, verbose, *, line_prefix=None, console_lock=None):
            if name == 'boom':
                raise OSError('spawn error')
            return REAL_RUN_STEP(name, step, log, verbose, line_prefix=line_prefix, console_lock=console_lock)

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
                mock.patch.object(runner, 'run_step', side_effect=flaky_run_step), \
                mock.patch('sys.stdout', Output()):
            code = cli.main(['full', '--concurrency', 'builds', '--max-builds', '1'])

        self.assertEqual(code, 1)
        report = json.loads((self.out / 'summary.json').read_text(encoding='utf-8'))
        by_name = {r['name']: r for r in report['checks']}
        self.assertEqual(by_name['boom']['status'], 'failed')
        self.assertIn('spawn error', by_name['boom']['failure_reason'])
        self.assertEqual(by_name['after_boom']['status'], 'passed')

    def test_fail_fast_parity_with_unavailable_and_reused_checks(self):
        def plan_unavail(_jobs):
            raise config.Unavailable('missing tool')

        results = {}
        for mode in ('serial', 'builds', 'full'):
            shared = self.root / f'shared-{mode}' / 'passes.json'
            out = self.root / f'out-{mode}'
            fake_checks = [
                config.Check('a', '', lambda _j: [self.py_step('s', kind='build')]),
                config.Check('b', '', plan_unavail),
                config.Check('c', '', lambda _j: [self.py_step('s', kind='build')]),
                config.Check('d', '', lambda _j: [self.py_step('s', kind='build')]),
            ]
            # Seed a shared pass for 'c'.
            state.record_shared_pass('c', 'fp-c', {'execution': {'source': dict(self.source)}}, path=shared)
            with mock.patch.object(config, 'ROOT', self.root), \
                    mock.patch.object(config, 'OUT', out), \
                    mock.patch.object(config, 'WINDOWS', False), \
                    mock.patch.object(config, 'GROUPS', False), \
                    mock.patch.object(config, 'CI', False), \
                    mock.patch.object(checks, 'CHECKS', fake_checks), \
                    mock.patch.object(state, 'revision', return_value='ccccccc'), \
                    mock.patch.object(state, 'source_snapshot', return_value=dict(self.source)), \
                    mock.patch.object(state, 'shared_passes_path', return_value=shared), \
                    mock.patch.object(state, 'fingerprint', side_effect=lambda c: f'fp-{c.name}'), \
                    mock.patch('sys.stdout', Output()):
                code = cli.main(['full', '--concurrency', mode, '--fail-fast'])
            self.assertEqual(code, 1)
            report = json.loads((out / 'summary.json').read_text(encoding='utf-8'))
            results[mode] = {r['name']: r['status'] for r in report['checks']}

        expected = {'a': 'passed', 'b': 'unavailable', 'c': 'reused', 'd': 'skipped_after_failure'}
        for mode in ('serial', 'builds', 'full'):
            self.assertEqual(results[mode], expected, mode)

    def test_windows_deps_cache_serializes_host_win_and_installer(self):
        hw = config.Check('host-win', '', lambda _j: [])
        inst = config.Check('installer', '', lambda _j: [])
        with mock.patch.object(config, 'WINDOWS', True), \
                mock.patch.dict(os.environ, {'DRIVELINK_DEPS_CACHE': 'C:/deps'}, clear=False):
            self.assertIn('win-deps', scheduler._effective_locks(hw))
            self.assertIn('win-deps', scheduler._effective_locks(inst))
        with mock.patch.object(config, 'WINDOWS', True), \
                mock.patch.dict(os.environ, {'DRIVELINK_DEPS_CACHE': ''}, clear=False):
            self.assertNotIn('win-deps', scheduler._effective_locks(hw))
            self.assertNotIn('win-deps', scheduler._effective_locks(inst))
