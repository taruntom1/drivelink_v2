"""Tests for JSON/text reports and GitHub Step Summary output."""
import json
import os
from pathlib import Path
import sys
import tempfile
import unittest
from unittest import mock

from ._helpers import Output, REAL_RUN_CHECK
from validation import checks, cli, config, report, runner, state


class ReportTest(unittest.TestCase):
    """Exercise reports through main without real builds or hardware."""

    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.out = Path(folder.name)
        self.shared_passes = self.out / 'shared' / 'passes.json'
        self.source = {'revision': 'a' * 40, 'dirty': False, 'worktree': str(self.out / 'wt')}
        self.checks = [config.Check(name, '', mock.Mock(return_value=[
            config.Step('step-a', ['x']),
            config.Step('step-b', ['y']),
        ])) for name in ('gen', 'native')]
        patches = [
            (config, 'OUT', self.out),
            (config, 'WINDOWS', False),
            (config, 'GROUPS', False),
            (config, 'CI', False),
            (checks, 'CHECKS', self.checks),
            (state, 'revision', mock.Mock(return_value='aaaaaaa')),
            (state, 'source_snapshot', mock.Mock(side_effect=lambda: dict(self.source))),
            (state, 'shared_passes_path', mock.Mock(return_value=self.shared_passes)),
            (state, 'fingerprint', mock.Mock(return_value='input-hash')),
            (runner, 'run_check', mock.Mock(side_effect=self.execute)),
        ]
        for target, name, value in patches:
            patch = mock.patch.object(target, name, value)
            patch.start()
            self.addCleanup(patch.stop)

    def execute(self, check, steps, previous, verbose, timings=None):
        (self.out / f'{check.name}.log').write_text('check output')
        if timings is not None:
            for step in steps:
                timings.append({'title': step.title, 'kind': step.kind, 'duration_seconds': 0.1})
        return False

    def run_main(self, *args):
        with mock.patch.object(sys, 'stdout', Output()) as output:
            code = cli.main(list(args) or ['full'])
        self.output = output.getvalue()
        summary = json.loads((self.out / 'summary.json').read_text())
        return code, summary

    def test_full_pass_has_sources_timings_logs_and_persisted_execution(self):
        code, summary = self.run_main()
        self.assertEqual(code, 0)
        self.assertEqual(summary['schema_version'], 1)
        self.assertEqual(summary['concurrency'], 'builds')
        self.assertEqual(summary['request']['concurrency'], 'builds')
        self.assertEqual(summary['request']['max_builds'], config.DEFAULT_MAX_BUILDS)
        self.assertEqual(summary['source'], self.source)
        self.assertEqual(summary['status'], 'passed')
        self.assertTrue(summary['full_gate_passed'])
        self.assertEqual(summary['omitted_checks'], [])
        self.assertEqual(summary['hardware_status'], 'not_run')
        self.assertLessEqual(summary['started_at'], summary['finished_at'])
        wt_state = json.loads((self.out / 'state.json').read_text())
        shared = json.loads(self.shared_passes.read_text())['passes']
        for record in summary['checks']:
            self.assertEqual(record['status'], 'passed')
            self.assertEqual(record['concurrency'], 'builds')
            self.assertEqual(record['input_fingerprint'], 'input-hash')
            self.assertGreaterEqual(record['duration_seconds'], 0)
            self.assertTrue(Path(record['log_path']).is_absolute())
            self.assertTrue(Path(record['log_path']).is_file())
            self.assertEqual(record['execution']['source'], self.source)
            self.assertEqual(shared[record['name']]['input-hash']['execution'], record['execution'])
            self.assertEqual(wt_state[record['name']], {'warned': False, 'build_dir': None})
            self.assertFalse(record['compiler_crash_retried'])
            self.assertEqual(record['steps'], [
                {'title': 'step-a', 'kind': 'test', 'duration_seconds': 0.1},
                {'title': 'step-b', 'kind': 'test', 'duration_seconds': 0.1},
            ])
        self.assertIsNone(summary['checks'][0]['ccache'])
        self.assertEqual(summary['checks'][1]['ccache'], 'off')
        self.assertIn('native      pass (ccache: off)', self.output)
        self.assertIn('Result: PASS', self.output)
        summary_output = ''.join(line for line in self.output.splitlines(keepends=True)
                                 if not line.rstrip().endswith('running...'))
        self.assertEqual((self.out / 'summary.txt').read_text(), summary_output)

    def test_report_records_ccache_on_when_launcher_is_configured(self):
        self.checks[1].plan.return_value = [
            config.Step('configure', ['cmake'], env={'CMAKE_CXX_COMPILER_LAUNCHER': '/usr/bin/ccache'}),
        ]
        code, summary = self.run_main()
        self.assertEqual(code, 0)
        self.assertIsNone(summary['checks'][0]['ccache'])
        self.assertEqual(summary['checks'][1]['ccache'], 'on')
        self.assertNotIn('(ccache: off)', self.output)

    def test_reuse_keeps_original_provenance_separate_from_current_revision(self):
        _, original = self.run_main()
        self.source = {'revision': 'b' * 40, 'dirty': True, 'worktree': str(self.out / 'wt')}
        runner.run_check.reset_mock()
        _, reused = self.run_main()
        self.assertEqual(reused['source'], self.source)
        self.assertTrue(reused['full_gate_passed'])
        runner.run_check.assert_not_called()
        for before, after in zip(original['checks'], reused['checks']):
            self.assertEqual(after['status'], 'reused')
            self.assertEqual(after['execution'], before['execution'])
            self.assertIsNone(after['duration_seconds'])
            self.assertIsNone(after['steps'])
            self.assertEqual(after['log_path'], before['log_path'])
        self.assertIn('pass (unchanged)', self.output)

    def test_legacy_cache_reuses_with_unknown_provenance_and_no_stale_log_claim(self):
        (self.out / 'state.json').write_text(json.dumps({
            'gen': {'result': 'pass', 'fingerprint': 'input-hash'}}))
        code, summary = self.run_main('--only', 'gen')
        self.assertEqual(code, 0)
        self.assertFalse(summary['full_gate_passed'])
        self.assertEqual(summary['omitted_checks'], ['native'])
        record = summary['checks'][0]
        self.assertEqual(record['status'], 'reused')
        self.assertIsNone(record['execution'])
        self.assertIsNone(record['steps'])
        self.assertIsNone(record['log_path'])
        self.assertIsNone(summary['checks'][1]['steps'])
        self.assertEqual(summary['checks'][1]['status'], 'not_selected')
        runner.run_check.assert_not_called()

    def test_fail_fast_distinguishes_failure_from_unexecuted_checks(self):
        def fail(check, steps, previous, verbose, timings=None):
            (self.out / f'{check.name}.log').write_text('boom')
            if timings is not None:
                timings.append({'title': steps[0].title, 'kind': steps[0].kind, 'duration_seconds': 0.25})
            raise config.Failed('compile failed (exit 3)', 'boom', warned=True)
        runner.run_check.side_effect = fail
        code, summary = self.run_main('full', '--fail-fast')
        self.assertEqual(code, 1)
        self.assertEqual(summary['status'], 'failed')
        self.assertFalse(summary['full_gate_passed'])
        failure, skipped = summary['checks']
        self.assertEqual(failure['status'], 'failed')
        self.assertEqual(failure['failure_reason'], 'compile failed (exit 3)')
        self.assertEqual(failure['diagnostic_excerpt'], 'boom')
        self.assertEqual(failure['steps'], [{'title': 'step-a', 'kind': 'test', 'duration_seconds': 0.25}])
        self.assertIsNotNone(failure['execution'])
        self.assertTrue(Path(failure['log_path']).is_file())
        self.assertEqual(skipped['status'], 'skipped_after_failure')
        self.assertIsNone(skipped['steps'])
        self.assertIsNone(skipped['log_path'])
        self.assertIsNone(skipped['execution'])
        self.assertEqual(runner.run_check.call_count, 1)
        wt_state = json.loads((self.out / 'state.json').read_text())
        self.assertTrue(wt_state['gen']['warned'])
        self.assertNotIn('native', wt_state)

    def test_unavailable_does_not_claim_an_old_log_or_prevent_other_checks(self):
        self.checks[0].plan.side_effect = config.Unavailable('PyYAML missing')
        (self.out / 'gen.log').write_text('old success')
        code, summary = self.run_main()
        self.assertEqual(code, 1)
        self.assertFalse(summary['full_gate_passed'])
        record = summary['checks'][0]
        self.assertEqual(record['status'], 'unavailable')
        self.assertEqual(record['failure_reason'], 'PyYAML missing')
        self.assertIsNone(record['execution'])
        self.assertIsNone(record['steps'])
        self.assertIsNone(record['log_path'])
        self.assertIsNone(record['duration_seconds'])
        self.assertEqual(summary['checks'][1]['status'], 'passed')

    def test_skip_cannot_claim_full_gate(self):
        code, summary = self.run_main('full', '--skip', 'native')
        self.assertEqual(code, 0)
        self.assertFalse(summary['full_gate_passed'])
        self.assertEqual(summary['request']['skip'], ['native'])
        self.assertEqual(summary['checks'][1]['status'], 'not_selected')

    def test_force_refreshes_execution_and_reports_compiler_retry(self):
        self.run_main()
        self.source['revision'] = 'b' * 40
        runner.run_check.side_effect = None
        runner.run_check.return_value = True
        _, summary = self.run_main('full', '--force')
        for record in summary['checks']:
            self.assertEqual(record['status'], 'passed')
            self.assertEqual(record['execution']['source'], self.source)
            self.assertTrue(record['compiler_crash_retried'])
        _, reused = self.run_main()
        self.assertTrue(reused['checks'][0]['compiler_crash_retried'])

    def test_unknown_fingerprints_are_null_and_never_reused(self):
        state.fingerprint.return_value = None
        self.run_main()
        runner.run_check.reset_mock()
        _, summary = self.run_main()
        self.assertEqual(runner.run_check.call_count, 2)
        self.assertIsNone(summary['checks'][0]['input_fingerprint'])
        self.assertEqual(summary['checks'][0]['status'], 'passed')

    def test_failed_atomic_publish_keeps_previous_report_and_cleans_temporary(self):
        self.run_main()
        previous = (self.out / 'summary.json').read_bytes()
        with mock.patch.object(state.os, 'replace', side_effect=OSError('cannot replace')):
            with self.assertRaises(OSError):
                report.write_report({'new': 'report'})
        self.assertEqual((self.out / 'summary.json').read_bytes(), previous)
        self.assertEqual(list(self.out.glob('summary-*.tmp')), [])

    def test_real_run_check_captures_step_timings_in_summary_json(self):
        self.checks[0].plan.return_value = [
            config.Step('alpha', [sys.executable, '-c', "print('a')"], cwd=self.out),
            config.Step('beta', [sys.executable, '-c', "print('b')"], cwd=self.out),
        ]
        with mock.patch.object(runner, 'run_check', REAL_RUN_CHECK):
            code, summary = self.run_main('--only', 'gen')
        self.assertEqual(code, 0)
        steps = summary['checks'][0]['steps']
        self.assertEqual([item['title'] for item in steps], ['alpha', 'beta'])
        self.assertEqual([item['kind'] for item in steps], ['test', 'test'])
        for item in steps:
            self.assertLessEqual(item['started_at'], item['finished_at'])
            self.assertGreaterEqual(item['duration_seconds'], 0)


class GitHubSummaryTest(unittest.TestCase):
    def test_format_duration_handles_none_seconds_minutes_and_rounding(self):
        self.assertEqual(report.format_duration(None), '-')
        self.assertEqual(report.format_duration(0.0), '0.0 s')
        self.assertEqual(report.format_duration(12.34), '12.3 s')
        self.assertEqual(report.format_duration(59.94), '59.9 s')
        self.assertEqual(report.format_duration(60.0), '60.0 s (1m 00s)')
        self.assertEqual(report.format_duration(119.99), '120.0 s (2m 00s)')

    def test_format_github_summary_renders_checks_steps_retries_failures_and_escapes(self):
        summary = {
            'status': 'failed',
            'request': {'only': ['gen', 'fw-s3']},
            'checks': [
                {
                    'name': 'gen',
                    'status': 'passed',
                    'duration_seconds': 3.5,
                    'compiler_crash_retried': False,
                    'steps': [
                        {'title': 'check | one', 'duration_seconds': 1.2},
                        {'title': 'check two', 'duration_seconds': 2.3},
                    ],
                },
                {
                    'name': 'fw-s3',
                    'status': 'failed',
                    'duration_seconds': 65.0,
                    'compiler_crash_retried': True,
                    'steps': [
                        {'title': 'prepare', 'duration_seconds': 5.0},
                        {'title': 'idf.py build', 'duration_seconds': 60.0},
                    ],
                },
                {
                    'name': 'native',
                    'status': 'reused',
                    'duration_seconds': None,
                    'compiler_crash_retried': False,
                    'steps': None,
                },
                {
                    'name': 'guide',
                    'status': 'not_selected',
                    'duration_seconds': None,
                    'compiler_crash_retried': False,
                    'steps': None,
                },
            ],
        }
        markdown = report.format_github_summary(summary)
        self.assertIn('### Validation timings (`gen fw-s3`) — FAIL', markdown)
        self.assertIn('| **gen** | *(total)* | passed | 3.5 s |', markdown)
        self.assertIn('| | check \\| one |  | 1.2 s |', markdown)
        self.assertIn('| | check two |  | 2.3 s |', markdown)
        self.assertIn('| **fw-s3** | *(total)* | failed (retried) | 65.0 s (1m 05s) |', markdown)
        self.assertIn('| | prepare |  | 5.0 s |', markdown)
        self.assertIn('| | idf.py build | failed | 60.0 s (1m 00s) |', markdown)
        self.assertIn('| **native** | - | reused | - |', markdown)
        self.assertNotIn('guide', markdown)

    def test_write_github_summary_appends_and_respects_missing_target(self):
        summary = {
            'status': 'passed',
            'request': {'mode': 'quick', 'only': None},
            'checks': [{'name': 'gen', 'status': 'passed', 'duration_seconds': 1.0,
                        'compiler_crash_retried': False, 'steps': []}],
        }
        with tempfile.TemporaryDirectory() as folder:
            summary_file = Path(folder) / 'step-summary.md'
            summary_file.write_text('existing\n', encoding='utf-8')
            report.write_github_summary(summary, path=summary_file)
            text = summary_file.read_text(encoding='utf-8')
            self.assertTrue(text.startswith('existing\n### Validation timings (`quick`) — PASS'))
        with mock.patch.dict(os.environ, {}, clear=True):
            report.write_github_summary(summary)

    def test_main_writes_step_summary_only_under_github_actions(self):
        with tempfile.TemporaryDirectory() as folder:
            out = Path(folder) / 'out'
            summary_file = Path(folder) / 'summary.md'
            fake_checks = [config.Check('gen', '', mock.Mock(return_value=[config.Step('s1', ['x'])]))]

            def fake_run_check(check, steps, previous, verbose, timings=None):
                (out / f'{check.name}.log').write_text('ok', encoding='utf-8')
                if timings is not None:
                    timings.append({'title': steps[0].title, 'duration_seconds': 0.5})
                return False

            with mock.patch.object(config, 'OUT', out), \
                    mock.patch.object(config, 'WINDOWS', False), \
                    mock.patch.object(checks, 'CHECKS', fake_checks), \
                    mock.patch.object(state, 'revision', return_value='aaaaaaa'), \
                    mock.patch.object(state, 'source_snapshot', return_value={'revision': 'a' * 40, 'dirty': False}), \
                    mock.patch.object(state, 'shared_passes_path', return_value=None), \
                    mock.patch.object(state, 'fingerprint', return_value=None), \
                    mock.patch.object(runner, 'run_check', side_effect=fake_run_check), \
                    mock.patch.object(sys, 'stdout', Output()), \
                    mock.patch.dict(os.environ, {'GITHUB_STEP_SUMMARY': str(summary_file)}):
                with mock.patch.object(config, 'GROUPS', False):
                    self.assertEqual(cli.main(['--only', 'gen']), 0)
                self.assertFalse(summary_file.exists())

                with mock.patch.object(config, 'GROUPS', True):
                    self.assertEqual(cli.main(['--only', 'gen']), 0)
                text = summary_file.read_text(encoding='utf-8')
                self.assertIn('### Validation timings (`gen`) — PASS', text)
                self.assertIn('| | s1 |  | 0.5 s |', text)
