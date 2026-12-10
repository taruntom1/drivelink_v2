"""Tests for fingerprinting, firmware version matching, and cross-worktree shared passes."""
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import threading
import unittest
from unittest import mock

from ._helpers import Output, TOOLS_DIR
from validation import checks, cli, config, plans, runner, state


class FingerprintTest(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.root = Path(folder.name)
        for name, value in (('ROOT', self.root), ('CI', False)):
            patch = mock.patch.object(config, name, value)
            patch.start()
            self.addCleanup(patch.stop)
        self.git('init', '-q')
        (self.root / 'plans').mkdir()
        for name in ('a.cpp', 'README.md', 'plans/status.md'):
            (self.root / name).write_text('first')
        self.code = config.Check('code', '', None)
        self.docs = config.Check('docs', '', None, reads_docs=True)

    def git(self, *args):
        subprocess.run(['git', '-c', 'user.name=test', '-c', 'user.email=test@example.com', *args],
                       cwd=self.root, check=True, capture_output=True)

    def prints(self):
        return state.fingerprint(self.code), state.fingerprint(self.docs)

    def test_staging_and_committing_do_not_change_it(self):
        before = self.prints()
        self.assertIsNotNone(before[0])
        self.git('add', '.')
        self.assertEqual(self.prints(), before)
        self.git('commit', '-q', '-m', 'first')
        self.assertEqual(self.prints(), before)

    def test_only_the_files_a_check_covers_change_it(self):
        code, docs = self.prints()
        (self.root / 'plans/status.md').write_text('second')
        self.assertEqual(self.prints(), (code, docs))
        (self.root / 'README.md').write_text('second')
        self.assertEqual(state.fingerprint(self.code), code)
        self.assertNotEqual(state.fingerprint(self.docs), docs)
        (self.root / 'a.cpp').write_text('second')
        self.assertNotEqual(state.fingerprint(self.code), code)

    def test_a_new_or_deleted_file_changes_it(self):
        self.git('add', '.')
        self.git('commit', '-q', '-m', 'first')
        code = state.fingerprint(self.code)
        (self.root / 'b.cpp').write_text('new')
        added = state.fingerprint(self.code)
        self.assertNotEqual(added, code)
        (self.root / 'b.cpp').unlink()
        (self.root / 'a.cpp').unlink()
        self.assertNotIn(state.fingerprint(self.code), (code, added))

    def test_scoped_inputs_ignore_unrelated_subsystems_and_respect_excludes(self):
        (self.root / 'firmware/targets/esp32s3/main').mkdir(parents=True)
        (self.root / 'firmware/test').mkdir(parents=True)
        (self.root / 'host/gui').mkdir(parents=True)
        (self.root / 'firmware/targets/esp32s3/main/app.cpp').write_text('v1')
        (self.root / 'firmware/test/t.cpp').write_text('v1')
        (self.root / 'host/gui/main.cpp').write_text('v1')
        fw = config.Check('fw-s3', '', None, inputs=('firmware', ':(exclude)firmware/test'))
        gui = config.Check('gui', '', None, inputs=('host/gui',))
        fw0, gui0 = state.fingerprint(fw), state.fingerprint(gui)
        (self.root / 'host/gui/main.cpp').write_text('v2')
        self.assertEqual(state.fingerprint(fw), fw0)
        self.assertNotEqual(state.fingerprint(gui), gui0)
        (self.root / 'firmware/test/t.cpp').write_text('v2')
        self.assertEqual(state.fingerprint(fw), fw0)
        (self.root / 'firmware/targets/esp32s3/main/app.cpp').write_text('v2')
        self.assertNotEqual(state.fingerprint(fw), fw0)

    def test_fw_version_matches_controls_reconfigure(self):
        desc = self.root / 'firmware/targets/esp32s3/build/project_description.json'
        desc.parent.mkdir(parents=True)
        desc.write_text(json.dumps({'project_version': '0.1.1+g1234567'}), encoding='utf-8')
        fake_version = mock.Mock(full=mock.Mock(return_value='0.1.1+g1234567'))
        with mock.patch.dict(sys.modules, {'version': fake_version}):
            self.assertTrue(plans.fw_version_matches())
            fake_version.full.return_value = '0.1.1+g9999999'
            self.assertFalse(plans.fw_version_matches())
            with mock.patch.object(config, 'CI', True):
                fake_version.full.return_value = '0.1.1+g1234567'
                self.assertFalse(plans.fw_version_matches())


class SharedPassesTest(unittest.TestCase):
    """Cross-worktree pass sharing in <git-common-dir>/drivelink-validate/passes.json."""

    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.base = Path(folder.name)
        self.wt1 = self.base / 'wt1'
        self.wt1.mkdir()
        self.git(self.wt1, 'init', '-q')
        (self.wt1 / '.gitignore').write_text('build/\n', encoding='utf-8')
        (self.wt1 / 'a.cpp').write_text('v1\n', encoding='utf-8')
        self.git(self.wt1, 'add', '.')
        self.git(self.wt1, 'commit', '-q', '-m', 'init')
        self.sha = subprocess.run(
            ['git', 'rev-parse', 'HEAD'], cwd=self.wt1, check=True, capture_output=True, text=True,
        ).stdout.strip()
        self.wt2 = self.base / 'wt2'
        self.git(self.wt1, 'worktree', 'add', '-q', '--detach', str(self.wt2), 'HEAD')
        self.addCleanup(
            lambda: subprocess.run(
                ['git', 'worktree', 'remove', '--force', str(self.wt2)],
                cwd=self.wt1, capture_output=True,
            )
        )

    @staticmethod
    def git(cwd, *args):
        subprocess.run(
            ['git', '-c', 'user.name=test', '-c', 'user.email=test@example.com', *args],
            cwd=cwd, check=True, capture_output=True,
        )

    def run_in_worktree(self, root, *args, check_fn=None, fake_checks=None):
        out = root / 'build' / 'validate'
        if fake_checks is None:
            fake_checks = [config.Check('gen', '', mock.Mock(return_value=[config.Step('s1', ['x'])]),
                                        build_dir=root / 'build/demo')]

        def default_run(check, steps, previous, verbose, timings=None):
            (out / f'{check.name}.log').write_text(f'ok from {root.name}', encoding='utf-8')
            if timings is not None:
                timings.append({'title': 's1', 'duration_seconds': 0.1})
            return False

        stdout = Output()
        run_fn = check_fn or default_run
        with mock.patch.object(config, 'ROOT', root), \
                mock.patch.object(config, 'OUT', out), \
                mock.patch.object(config, 'CI', False), \
                mock.patch.object(config, 'WINDOWS', False), \
                mock.patch.object(config, 'GROUPS', False), \
                mock.patch.object(checks, 'CHECKS', fake_checks), \
                mock.patch.object(runner, 'run_check', side_effect=run_fn) as run_mock, \
                mock.patch('sys.stdout', stdout):
            code = cli.main(list(args) or ['--only', 'gen'])
        report = json.loads((out / 'summary.json').read_text(encoding='utf-8'))
        return code, report, stdout.getvalue(), run_mock

    def test_shared_pass_reused_across_two_git_worktrees_with_provenance(self):
        code1, rep1, _, run1 = self.run_in_worktree(self.wt1)
        self.assertEqual(code1, 0)
        self.assertEqual(run1.call_count, 1)
        passes_file = (self.wt1 / '.git' / 'drivelink-validate' / 'passes.json').resolve()
        self.assertTrue(passes_file.is_file())
        self.assertEqual(rep1['checks'][0]['status'], 'passed')
        self.assertEqual(rep1['checks'][0]['execution']['source']['worktree'], str(self.wt1.resolve()))

        code2, rep2, out2, run2 = self.run_in_worktree(self.wt2)
        self.assertEqual(code2, 0)
        run2.assert_not_called()
        rec2 = rep2['checks'][0]
        self.assertEqual(rec2['status'], 'reused')
        self.assertIsNone(rec2['duration_seconds'])
        self.assertIsNone(rec2['steps'])
        self.assertEqual(rep2['source']['worktree'], str(self.wt2.resolve()))
        self.assertEqual(rec2['execution']['source']['worktree'], str(self.wt1.resolve()))
        self.assertEqual(rec2['execution']['source']['revision'], self.sha)
        self.assertFalse(rec2['execution']['source']['dirty'])
        self.assertIn('pass (unchanged)', out2)
        self.assertIn(f'[from {self.wt1.name} @ {self.sha[:7]}]', out2)

    def test_force_ignores_shared_pass_and_refreshes_provenance(self):
        self.run_in_worktree(self.wt1)
        code, rep, _, run_mock = self.run_in_worktree(self.wt2, '--only', 'gen', '--force')
        self.assertEqual(code, 0)
        self.assertEqual(run_mock.call_count, 1)
        rec = rep['checks'][0]
        self.assertEqual(rec['status'], 'passed')
        self.assertEqual(rec['execution']['source']['worktree'], str(self.wt2.resolve()))

    def test_changed_fingerprint_misses_and_keeps_previous_fingerprint(self):
        self.run_in_worktree(self.wt1)
        (self.wt2 / 'a.cpp').write_text('v2\n', encoding='utf-8')
        code, rep_miss, _, run_miss = self.run_in_worktree(self.wt2)
        self.assertEqual(code, 0)
        self.assertEqual(run_miss.call_count, 1)
        self.assertEqual(rep_miss['checks'][0]['status'], 'passed')

        passes_file = (self.wt1 / '.git' / 'drivelink-validate' / 'passes.json').resolve()
        buckets = json.loads(passes_file.read_text(encoding='utf-8'))['passes']['gen']
        self.assertEqual(len(buckets), 2)

        # Reverting returns to the first fingerprint and reuses wt1's pass.
        (self.wt2 / 'a.cpp').write_text('v1\n', encoding='utf-8')
        code, rep_hit, _, run_hit = self.run_in_worktree(self.wt2)
        self.assertEqual(code, 0)
        run_hit.assert_not_called()
        self.assertEqual(rep_hit['checks'][0]['status'], 'reused')
        self.assertEqual(rep_hit['checks'][0]['execution']['source']['worktree'], str(self.wt1.resolve()))

    def test_corrupt_passes_file_is_ignored_and_healed_on_next_pass(self):
        passes_file = (self.wt1 / '.git' / 'drivelink-validate' / 'passes.json').resolve()
        passes_file.parent.mkdir(parents=True, exist_ok=True)
        for bad in ('{not valid json', '[]', json.dumps({'passes': []}), json.dumps({'passes': {'gen': 'bad'}})):
            with self.subTest(bad=bad):
                passes_file.write_text(bad, encoding='utf-8')
                code, rep, _, run_mock = self.run_in_worktree(self.wt2)
                self.assertEqual(code, 0)
                self.assertEqual(run_mock.call_count, 1)
                self.assertEqual(rep['checks'][0]['status'], 'passed')
                healed = json.loads(passes_file.read_text(encoding='utf-8'))
                self.assertIn('gen', healed['passes'])

    def test_per_worktree_state_isolates_warned_and_avoids_stale_log(self):
        def fail_warned(check, steps, previous, verbose, timings=None):
            (self.wt2 / 'build/validate/gen.log').write_text('local warning failure', encoding='utf-8')
            if timings is not None:
                timings.append({'title': 's1', 'duration_seconds': 0.1})
            raise config.Failed('warned', 'x: warning: bad', warned=True)

        code_fail, _, _, _ = self.run_in_worktree(self.wt2, check_fn=fail_warned)
        self.assertEqual(code_fail, 1)

        code_ok, rep1, _, _ = self.run_in_worktree(self.wt1)
        self.assertEqual(code_ok, 0)
        Path(rep1['checks'][0]['log_path']).unlink()

        code_reuse, rep2, _, run_reuse = self.run_in_worktree(self.wt2)
        self.assertEqual(code_reuse, 0)
        run_reuse.assert_not_called()
        self.assertEqual(rep2['checks'][0]['status'], 'reused')
        self.assertIsNone(rep2['checks'][0]['log_path'])
        state2 = json.loads((self.wt2 / 'build/validate/state.json').read_text(encoding='utf-8'))
        self.assertTrue(state2['gen']['warned'])
        self.assertEqual(state2['gen']['build_dir'], str(self.wt2 / 'build/demo'))

    def test_atomic_write_failure_preserves_existing_passes_and_cleans_temp(self):
        self.run_in_worktree(self.wt1)
        passes_file = (self.wt1 / '.git' / 'drivelink-validate' / 'passes.json').resolve()
        previous = passes_file.read_bytes()
        with mock.patch.object(state.os, 'replace', side_effect=OSError('disk full')):
            with self.assertRaises(OSError):
                state.record_shared_pass('gen', 'new-fp', {'execution': {}}, path=passes_file)
        self.assertEqual(passes_file.read_bytes(), previous)
        self.assertEqual(list(passes_file.parent.glob('passes-*.tmp')), [])

    def test_concurrent_shared_pass_writes_keep_all_entries(self):
        passes_file = (self.wt1 / '.git' / 'drivelink-validate' / 'passes.json').resolve()
        errors = []

        def worker(idx):
            try:
                state.record_shared_pass('gen', f'fp-{idx}', {'idx': idx}, path=passes_file)
            except BaseException as exc:  # pragma: no cover
                errors.append(exc)

        threads = [threading.Thread(target=worker, args=(i,)) for i in range(12)]
        for thread in threads:
            thread.start()
        for thread in threads:
            thread.join()

        self.assertEqual(errors, [])
        loaded = state.load_shared_passes(passes_file)
        self.assertEqual(set(loaded['gen']), {f'fp-{i}' for i in range(12)})

    def test_ci_disables_shared_passes_path(self):
        with mock.patch.object(config, 'CI', True):
            self.assertIsNone(state.shared_passes_path())

    def test_prunes_oldest_fingerprints_per_check(self):
        passes_file = (self.wt1 / '.git' / 'drivelink-validate' / 'passes.json').resolve()
        with mock.patch.object(config, 'SHARED_PASSES_MAX_PER_CHECK', 3):
            for i in range(5):
                state.record_shared_pass('gen', f'fp-{i}', {'idx': i}, path=passes_file)
        loaded = state.load_shared_passes(passes_file)
        self.assertEqual(list(loaded['gen']), ['fp-2', 'fp-3', 'fp-4'])

    def test_reused_upstream_producer_from_other_worktree_reruns_before_consumer_and_stale_artifacts_not_shared(self):
        deb_calls = []
        apt_calls = []

        def make_checks(root):
            def plan_deb(_jobs):
                return [config.Step('pkg', ['x'], cwd=root, kind='build')]

            def plan_apt(_jobs):
                return [config.Step('repo', ['x'], cwd=root, kind='build')]

            return [
                config.Check('deb', '', plan_deb, inputs=('host',),
                             artifacts_dir='build/deb', artifacts_glob='*.deb'),
                config.Check('apt-repo', '', plan_apt, inputs=('host', 'packaging/apt'),
                             after=('deb',)),
            ]

        for wt in (self.wt1, self.wt2):
            (wt / 'host').mkdir(exist_ok=True)
            (wt / 'host/lib.cpp').write_text('v1\n', encoding='utf-8')
            (wt / 'packaging/apt').mkdir(parents=True, exist_ok=True)
            (wt / 'packaging/apt/repo.conf').write_text('v1\n', encoding='utf-8')
        self.git(self.wt1, 'add', '.')
        self.git(self.wt1, 'commit', '-q', '-m', 'pkg files')
        self.git(self.wt2, 'reset', '-q', '--hard', 'HEAD')

        def runner_for(root):
            def run_fn(check, steps, previous, verbose, timings=None):
                out = root / 'build' / 'validate'
                (out / f'{check.name}.log').write_text(f'{check.name} ok', encoding='utf-8')
                if check.name == 'deb':
                    deb_calls.append(root.name)
                    deb_dir = root / 'build/deb'
                    deb_dir.mkdir(parents=True, exist_ok=True)
                    (deb_dir / 'pkg.deb').write_bytes(b'fresh-' + (root / 'host/lib.cpp').read_bytes())
                elif check.name == 'apt-repo':
                    apt_calls.append(root.name)
                    deb_file = root / 'build/deb/pkg.deb'
                    if not deb_file.is_file():
                        raise config.Failed('missing build/deb/pkg.deb')
                return False

            return run_fn

        # wt1 builds deb and passes apt-repo.
        c1, _, _, _ = self.run_in_worktree(
            self.wt1, '--only', 'deb', 'apt-repo',
            fake_checks=make_checks(self.wt1), check_fn=runner_for(self.wt1),
        )
        self.assertEqual(c1, 0)
        self.assertEqual(deb_calls, ['wt1'])
        self.assertEqual(apt_calls, ['wt1'])

        # wt2 has stale build/deb (or missing) and edits packaging/apt/repo.conf (apt-repo only).
        # Even though deb's fingerprint matches wt1, deb MUST re-run in wt2 before apt-repo.
        (self.wt2 / 'build/deb').mkdir(parents=True, exist_ok=True)
        (self.wt2 / 'build/deb/pkg.deb').write_bytes(b'stale-from-older-commit')
        (self.wt2 / 'packaging/apt/repo.conf').write_text('v2\n', encoding='utf-8')
        deb_calls.clear()
        apt_calls.clear()
        c2, r2, _, _ = self.run_in_worktree(
            self.wt2, '--only', 'deb', 'apt-repo',
            fake_checks=make_checks(self.wt2), check_fn=runner_for(self.wt2),
        )
        self.assertEqual(c2, 0)
        self.assertEqual(deb_calls, ['wt2'])
        self.assertEqual(apt_calls, ['wt2'])
        by_name = {rec['name']: rec for rec in r2['checks']}
        self.assertEqual(by_name['deb']['status'], 'passed')
        self.assertEqual(by_name['apt-repo']['status'], 'passed')
        self.assertEqual((self.wt2 / 'build/deb/pkg.deb').read_bytes(),
                         b'fresh-' + (self.wt2 / 'host/lib.cpp').read_bytes())

        # If wt2 has stale build/deb and runs `--only apt-repo` alone without deb,
        # apt-repo's pass MUST NOT be shared into passes.json.
        (self.wt2 / 'packaging/apt/repo.conf').write_text('v3\n', encoding='utf-8')
        (self.wt2 / 'build/deb/pkg.deb').write_bytes(b'tampered-stale')
        c3, _, _, _ = self.run_in_worktree(
            self.wt2, '--only', 'apt-repo',
            fake_checks=make_checks(self.wt2), check_fn=runner_for(self.wt2),
        )
        self.assertEqual(c3, 0)
        passes_file = (self.wt1 / '.git' / 'drivelink-validate' / 'passes.json').resolve()
        apt_bucket = state.load_shared_passes(passes_file).get('apt-repo', {})
        with mock.patch.object(config, 'ROOT', self.wt2), mock.patch.object(config, 'CI', False):
            v3_fp = state.fingerprint(make_checks(self.wt2)[1])
        self.assertNotIn(v3_fp, apt_bucket)

    def test_reused_pass_verifies_log_sha256_before_claiming_log_path(self):
        c1, rep1, _, _ = self.run_in_worktree(self.wt1)
        self.assertEqual(c1, 0)
        log_path = Path(rep1['checks'][0]['log_path'])
        self.assertTrue(log_path.is_file())

        # Overwrite wt1's log with a later failing run's output: wt2 must not claim it.
        log_path.write_text('later failing log', encoding='utf-8')
        c2, rep2, _, run2 = self.run_in_worktree(self.wt2)
        self.assertEqual(c2, 0)
        run2.assert_not_called()
        self.assertEqual(rep2['checks'][0]['status'], 'reused')
        self.assertIsNone(rep2['checks'][0]['log_path'])

    def test_record_shared_pass_failure_warns_without_crashing_serial_or_builds(self):
        for mode in ('serial', 'builds'):
            with self.subTest(mode=mode), \
                    mock.patch.object(state, 'record_shared_pass', side_effect=PermissionError('antivirus lock')):
                code, rep, out, _ = self.run_in_worktree(
                    self.wt1, '--only', 'gen', '--force', '--concurrency', mode,
                )
            self.assertEqual(code, 0)
            self.assertEqual(rep['checks'][0]['status'], 'passed')
            self.assertIn('warning: could not record shared pass', out)

    def test_passes_lock_protects_concurrent_multiprocess_writes(self):
        passes_file = (self.wt1 / '.git' / 'drivelink-validate' / 'passes.json').resolve()
        tools_dir = str(TOOLS_DIR)
        worker_code = (
            'import pathlib, sys; '
            f'sys.path.insert(0, {tools_dir!r}); '
            'from validation import state; '
            'p = pathlib.Path(sys.argv[1]); '
            'idx = int(sys.argv[2]); '
            "state.record_shared_pass('gen', f'proc-fp-{idx}', {'idx': idx}, path=p)"
        )
        procs = [
            subprocess.Popen([sys.executable, '-c', worker_code, str(passes_file), str(i)],
                             stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
            for i in range(6)
        ]
        for proc in procs:
            out, err = proc.communicate(timeout=30)
            self.assertEqual(proc.returncode, 0, (out, err))
        loaded = state.load_shared_passes(passes_file)
        self.assertEqual(set(loaded['gen']), {f'proc-fp-{i}' for i in range(6)})
