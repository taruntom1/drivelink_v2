"""Tests for CI workflow timeouts, push triggers, and compiler/FetchContent cache gates."""
import unittest

from ._helpers import parse_yaml_subset
from validation import config


class WorkflowTimeoutsTest(unittest.TestCase):
    @staticmethod
    def parse_ci_workflow():
        text = (config.ROOT / '.github/workflows/ci.yml').read_text(encoding='utf-8')
        lines = text.splitlines()
        push_branches = []
        jobs = {}
        section = None
        in_push = False
        current_job = None
        for raw in lines:
            stripped = raw.strip()
            if not stripped or stripped.startswith('#'):
                continue
            indent = len(raw) - len(raw.lstrip(' '))
            if indent == 0:
                section = stripped.rstrip(':')
                in_push = False
                current_job = None
                continue
            if section == 'on':
                if indent == 2:
                    in_push = stripped.startswith('push:')
                elif in_push and stripped.startswith('branches:'):
                    inside = stripped.partition('[')[2].rpartition(']')[0]
                    push_branches = [item.strip() for item in inside.split(',') if item.strip()]
            elif section == 'jobs':
                if indent == 2 and stripped.endswith(':'):
                    current_job = stripped[:-1]
                    jobs[current_job] = None
                elif indent == 4 and current_job and stripped.startswith('timeout-minutes:'):
                    value = stripped.partition(':')[2].strip()
                    jobs[current_job] = int(value)
        return push_branches, jobs

    def test_every_ci_job_has_timeout_and_expected_push_triggers(self):
        push_branches, jobs = self.parse_ci_workflow()
        self.assertCountEqual(push_branches, ['main'])
        self.assertGreaterEqual(len(jobs), 17)
        for job, timeout in jobs.items():
            with self.subTest(job=job):
                self.assertIsNotNone(timeout, f'{job} is missing job-level timeout-minutes')
                self.assertGreater(timeout, 0)


class WorkflowCacheTest(unittest.TestCase):
    """Enforce CI compiler and FetchContent cache wiring and save gates (stdlib only)."""
    EXPECTED_CCACHE_JOBS = {
        'host-windows-tests', 'host-windows-package', 'host-linux-tests', 'agent',
        'ros', 'linux-package', 'ros-deb', 'firmware', 'aux-s3', 'firmware-package',
        'fw-h723', 'native-tests',
    }
    EXPECTED_DEPS_JOBS = {
        'host-windows-tests', 'host-windows-package', 'host-linux-tests', 'agent',
        'ros', 'linux-package', 'ros-deb',
    }
    PUSH_SAVE_GATE = "github.event_name == 'push' && github.ref == 'refs/heads/main'"

    @classmethod
    def setUpClass(cls):
        cls.ci = parse_yaml_subset((config.ROOT / '.github/workflows/ci.yml').read_text(encoding='utf-8'))
        cls.action = parse_yaml_subset(
            (config.ROOT / '.github/actions/ccache/action.yml').read_text(encoding='utf-8'))
        cls.jobs = cls.ci['jobs']

    def test_compiling_jobs_use_ccache_action_and_push_only_save(self):
        ccache_jobs = set()
        save_ccache_jobs = set()
        for job, spec in self.jobs.items():
            steps = spec.get('steps', [])
            if not isinstance(steps, list):
                continue
            uses_ccache = [s for s in steps if s.get('uses') == './.github/actions/ccache']
            saves = [s for s in steps if s.get('uses') == 'actions/cache/save@v4']
            for save in saves:
                self.assertIn(self.PUSH_SAVE_GATE, save.get('if', ''),
                              f'{job} save step {save.get("name")} must only run on pushes to main')
            if uses_ccache:
                self.assertEqual(len(uses_ccache), 1, job)
                ccache_jobs.add(job)
                ccache_saves = [s for s in saves if s.get('name') == 'Save compiler cache']
                self.assertEqual(len(ccache_saves), 1, job)
                self.assertEqual(ccache_saves[0].get('if'), self.PUSH_SAVE_GATE, job)
                save_ccache_jobs.add(job)
                stats_steps = [s for s in steps if s.get('name') == 'Compiler cache stats']
                self.assertEqual(len(stats_steps), 1, job)
                self.assertIn("always() && !startsWith(github.ref, 'refs/tags/v')", stats_steps[0].get('if', ''), job)
                self.assertIn('GITHUB_STEP_SUMMARY', stats_steps[0].get('run', ''), job)
                self.assertIn(' -s', stats_steps[0].get('run', ''), job)
            else:
                self.assertEqual(saves, [], f'non-compiling job {job} should not save caches')

        self.assertEqual(ccache_jobs, self.EXPECTED_CCACHE_JOBS)
        self.assertEqual(save_ccache_jobs, self.EXPECTED_CCACHE_JOBS)

    def test_ccache_keys_are_distinct_and_idf_sets_flag(self):
        seen_tuples = {}
        for job in self.EXPECTED_CCACHE_JOBS:
            step = next(s for s in self.jobs[job]['steps'] if s.get('uses') == './.github/actions/ccache')
            inputs = step['with']
            for field in ('job', 'os', 'arch', 'toolchain', 'max-size'):
                self.assertTrue(inputs.get(field), f'{job} missing ccache input {field}')
            key_tuple = (inputs['job'], inputs['os'], inputs['arch'], inputs['toolchain'])
            self.assertNotIn(key_tuple, seen_tuples, f'{job} collides with {seen_tuples.get(key_tuple)}')
            seen_tuples[key_tuple] = job
            if job in ('firmware', 'aux-s3', 'firmware-package'):
                self.assertEqual(inputs.get('idf'), 'true', job)
            else:
                self.assertNotEqual(inputs.get('idf'), 'true', job)

        win_test_tc = next(s for s in self.jobs['host-windows-tests']['steps']
                           if s.get('uses') == './.github/actions/ccache')['with']['toolchain']
        win_pkg_tc = next(s for s in self.jobs['host-windows-package']['steps']
                          if s.get('uses') == './.github/actions/ccache')['with']['toolchain']
        self.assertNotEqual(win_test_tc, win_pkg_tc)
        linux_test_tc = next(s for s in self.jobs['host-linux-tests']['steps']
                             if s.get('uses') == './.github/actions/ccache')['with']['toolchain']
        linux_pkg_tc = next(s for s in self.jobs['linux-package']['steps']
                            if s.get('uses') == './.github/actions/ccache')['with']['toolchain']
        self.assertNotEqual(linux_test_tc, linux_pkg_tc)

    def test_ccache_action_exports_settings_and_disables_on_tags(self):
        steps = self.action['runs']['steps']
        tag_steps = [s for s in steps if "startsWith(github.ref, 'refs/tags/v')" in s.get('if', '')
                     and not s['if'].lstrip('${{ ').startswith('!')]
        self.assertEqual(len(tag_steps), 2)
        for step in tag_steps:
            self.assertIn('CCACHE_DISABLE=1', step['run'])

        win_install = next(s for s in steps if 'setup_windows.py ccache' in s.get('run', ''))
        self.assertIn("!startsWith(github.ref, 'refs/tags/v')", win_install['if'])
        self.assertIn("runner.os == 'Windows'", win_install['if'])

        restore = next(s for s in steps if s.get('uses') == 'actions/cache/restore@v4')
        self.assertIn("!startsWith(github.ref, 'refs/tags/v')", restore['if'])

        config_text = '\n'.join(s.get('run', '') for s in steps if str(s.get('id', '')).startswith('config-'))
        for var in ('CCACHE_DIR', 'CCACHE_BASEDIR', 'CCACHE_NOHASHDIR', 'CCACHE_COMPILERCHECK',
                    'CCACHE_MAXSIZE', 'DRIVELINK_CCACHE_BIN', 'IDF_CCACHE_ENABLE'):
            self.assertIn(var, config_text)

    def test_fetchcontent_cache_wired_with_deps_key_and_tag_guard(self):
        changes = self.jobs['changes']
        self.assertIn('deps_key', changes['outputs'])
        changes_run = '\n'.join(s.get('run', '') for s in changes['steps'])
        self.assertIn('tools/validate.py --deps-key', changes_run)

        deps_restore_jobs = set()
        deps_save_jobs = set()
        for job, spec in self.jobs.items():
            for key, val in spec.get('env', {}).items():
                self.assertNotIn('runner.', str(val), f'{job} job-level env {key} cannot reference runner.*')
            steps = spec.get('steps', [])
            if not isinstance(steps, list):
                continue
            restores = [s for s in steps if s.get('name') == 'Restore FetchContent cache']
            saves = [s for s in steps if s.get('name') == 'Save FetchContent cache']
            if restores or saves:
                self.assertEqual(len(restores), 1, job)
                self.assertEqual(len(saves), 1, job)
                self.assertEqual(restores[0].get('uses'), 'actions/cache/restore@v4', job)
                self.assertIn("!startsWith(github.ref, 'refs/tags/v')", restores[0].get('if', ''), job)
                self.assertEqual(saves[0].get('uses'), 'actions/cache/save@v4', job)
                self.assertIn("steps.deps-cache.outputs.cache-hit != 'true'", saves[0].get('if', ''), job)
                self.assertIn(self.PUSH_SAVE_GATE, saves[0].get('if', ''), job)
                validate_step = next(s for s in steps if 'validate.py --only' in s.get('run', ''))
                env_val = validate_step.get('env', {}).get('DRIVELINK_DEPS_CACHE', '')
                self.assertIn("!startsWith(github.ref, 'refs/tags/v')", env_val, job)
                deps_restore_jobs.add(job)
                deps_save_jobs.add(job)

        self.assertEqual(deps_restore_jobs, self.EXPECTED_DEPS_JOBS)
        self.assertEqual(deps_save_jobs, self.EXPECTED_DEPS_JOBS)

    def test_tag_builds_disable_caches_and_document_toolcache_exceptions(self):
        # Every compiler/FetchContent cache restore/save and GHCR image job must be off on v* tags;
        # only the two documented toolcache exceptions (windows-qt and setup-node npm) use actions/cache.
        toolcache_exceptions = {'guide-preview', 'apt-publish'}
        for job, spec in self.jobs.items():
            steps = spec.get('steps', [])
            if not isinstance(steps, list):
                continue
            for step in steps:
                uses = str(step.get('uses', ''))
                if uses.startswith('actions/cache'):
                    cond = str(step.get('if', ''))
                    is_guarded = ("!startsWith(github.ref, 'refs/tags/v')" in cond
                                  or self.PUSH_SAVE_GATE in cond)
                    self.assertTrue(is_guarded, f'{job} cache step {step.get("name")} must be off on tags')
                if uses == 'actions/setup-node@v4':
                    self.assertIn(job, toolcache_exceptions)
                if uses == './.github/actions/windows-qt':
                    self.assertIn(job, {'host-windows-tests', 'host-windows-package'})

        changes_run = '\n'.join(str(s.get('run', '')) for s in self.jobs['changes']['steps'])
        self.assertIn('refs/tags/v*', changes_run)
        self.assertIn('--stock', changes_run)
        for img_job in ('images-build', 'images'):
            self.assertIn("!startsWith(github.ref, 'refs/tags/v')", str(self.jobs[img_job].get('if', '')))
