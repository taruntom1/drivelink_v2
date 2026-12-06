"""Tests for the pure parts of tools/validate.py."""
from pathlib import Path
import io
import json
import ctypes
import os
import signal
import subprocess
import sys
import tempfile
import time
import unittest
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import validate  # noqa: E402


class SelectTest(unittest.TestCase):
    def test_quick_is_the_fast_checks_for_this_os(self):
        self.assertEqual(validate.select('quick', None, None, windows=True)[0],
                         ['gen', 'native', 'aux-native', 'host-win'])
        self.assertEqual(validate.select('quick', None, None, windows=False)[0],
                         ['gen', 'native', 'aux-native', 'host-linux', 'agent'])

    def test_full_is_every_check_of_this_os(self):
        chosen, left_out = validate.select('full', None, None, windows=True)
        self.assertEqual(chosen, [check.name for check in validate.CHECKS])
        self.assertEqual(left_out, [])
        self.assertNotIn('host-win', validate.select('full', None, None, windows=False)[0])

    def test_only_and_skip_keep_the_run_order_and_report_the_rest(self):
        chosen, left_out = validate.select('quick', ['fw', 'gen'], None, windows=True)
        self.assertEqual(chosen, ['gen', 'fw'])
        self.assertIn('fw-nolog', left_out)
        chosen, left_out = validate.select('full', None, ['host-linux'], windows=True)
        self.assertNotIn('host-linux', chosen)
        self.assertEqual(left_out, ['host-linux'])

    def test_an_unknown_or_foreign_check_is_an_error(self):
        with self.assertRaises(SystemExit):
            validate.select('full', ['nope'], None)
        with self.assertRaises(SystemExit):
            validate.select('full', ['host-win'], None, windows=False)


class ParsingTest(unittest.TestCase):
    def test_warning_lines_match_what_ci_grepped(self):
        output = ('main.cpp:3:9: warning: unused variable [-Wunused-variable]\n'
                  'CMake Warning at CMakeLists.txt:4 (message):\n'
                  '[12/40] Building CXX object main.cpp.obj\n')
        self.assertEqual(validate.warning_lines(output),
                         ['main.cpp:3:9: warning: unused variable [-Wunused-variable]'])

    def test_parse_env_reads_only_what_follows_the_marker(self):
        env = validate.parse_env('noise=1\n--m--\nPath=C:\\a;C:\\b\nIDF_PATH=C:\\idf\nA=b=c\n', '--m--')
        self.assertEqual(env, {'PATH': 'C:\\a;C:\\b', 'IDF_PATH': 'C:\\idf', 'A': 'b=c'})


class HostWindowsToolchainTest(unittest.TestCase):
    def plan(self, version):
        result = subprocess.CompletedProcess([], 0, stdout=version + '\n', stderr='')
        with mock.patch.object(validate.Path, 'is_dir', return_value=True), \
                mock.patch.object(validate.subprocess, 'run', return_value=result) as run, \
                mock.patch.dict(validate.os.environ, {'PATH': 'C:/Strawberry/c/bin'}):
            steps = validate.plan_host_win('2')
            self.assertEqual(run.call_args.args[0][0], str(validate.QT_DIRS[0] / 'g++.exe'))
            return steps

    def test_selected_qt_compiler_and_runtime_precede_runner_tools(self):
        steps = self.plan('13.1.0')
        path = steps[0].env['PATH'].split(';')
        self.assertEqual(path[:3], list(map(str, validate.QT_DIRS)))
        self.assertEqual(steps[0].argv, ['cmake', '--preset', 'windows-mingw'])
        self.assertIn('--parallel', steps[2].argv)
        self.assertEqual(steps[2].argv[steps[2].argv.index('--parallel') + 1], '2')
        self.assertEqual(steps[-1].title, 'installed packages')

    def test_ctest_jobs_is_capped_and_honors_low_jobs(self):
        self.assertEqual(validate.ctest_jobs('1'), '1')
        self.assertEqual(validate.ctest_jobs('3'), '3')
        self.assertEqual(validate.ctest_jobs('16'), '4')
        self.assertEqual(validate.ctest_jobs('16', cap=2), '2')
        result = subprocess.CompletedProcess([], 0, stdout='13.1.0\n', stderr='')
        with mock.patch.object(validate.Path, 'is_dir', return_value=True), \
                mock.patch.object(validate.subprocess, 'run', return_value=result):
            steps = validate.plan_host_win('16')
        self.assertEqual(steps[2].argv[steps[2].argv.index('--parallel') + 1], '2')

    def test_other_mingw_versions_are_refused(self):
        for version in ('12.2.0', '15.1.0', ''):
            with self.subTest(version=version), self.assertRaises(validate.Unavailable):
                self.plan(version)

    def test_a_missing_or_broken_compiler_reports_a_missing_prerequisite(self):
        for error in (FileNotFoundError('missing compiler'), subprocess.CalledProcessError(1, 'g++')):
            with self.subTest(error=error), \
                    mock.patch.object(validate.Path, 'is_dir', return_value=True), \
                    mock.patch.object(validate.subprocess, 'run', side_effect=error), \
                    self.assertRaises(validate.Unavailable):
                validate.plan_host_win('2')


class NativeToolchainTest(unittest.TestCase):
    def windows_plan(self, missing=None):
        def exists(path):
            return path.name != missing

        with mock.patch.object(validate, 'WINDOWS', True), \
                mock.patch.object(validate, 'need_yaml'), \
                mock.patch.object(validate.Path, 'is_file', exists), \
                mock.patch.dict(validate.os.environ, {'PATH': 'C:/Strawberry/c/bin'}):
            return validate.plan_native('2')

    def test_windows_ignores_strawberry_and_keeps_ucrt_runtime_first(self):
        steps = self.windows_plan()
        configure = steps[0]
        self.assertEqual(configure.argv[0], (validate.QT_DIRS[1] / 'cmake.exe').as_posix())
        self.assertIn('-DCMAKE_C_COMPILER=' + (validate.UCRT_BIN / 'gcc.exe').as_posix(),
                      configure.argv)
        self.assertIn('-DCMAKE_CXX_COMPILER=' + (validate.UCRT_BIN / 'g++.exe').as_posix(),
                      configure.argv)
        self.assertIn('-DCMAKE_MAKE_PROGRAM=' + (validate.QT_DIRS[2] / 'ninja.exe').as_posix(),
                      configure.argv)
        build = configure.argv[configure.argv.index('-B') + 1]
        self.assertEqual(build, 'firmware/test/native/build/ucrt64')
        for step in steps:
            self.assertIn(build, step.argv)
            self.assertEqual(step.env['PATH'].split(';')[0], str(validate.UCRT_BIN))
        self.assertEqual(steps[2].argv[0], (validate.QT_DIRS[1] / 'ctest.exe').as_posix())

    def test_missing_windows_tool_never_falls_back_to_path(self):
        for tool in ('gcc.exe', 'g++.exe', 'cmake.exe', 'ctest.exe', 'ninja.exe'):
            with self.subTest(tool=tool):
                with self.assertRaises(validate.Unavailable) as error:
                    self.windows_plan(missing=tool)
                self.assertIn(tool, str(error.exception))

    def test_linux_keeps_native_tools_and_build_directory(self):
        with mock.patch.object(validate, 'WINDOWS', False), \
                mock.patch.object(validate, 'need_yaml'), \
                mock.patch.object(validate, 'need') as need:
            steps = validate.plan_native('2')
        need.assert_called_once_with('cmake', 'ctest', 'ninja', 'gcc', 'g++')
        self.assertIn('firmware/test/native/build', steps[0].argv)
        self.assertTrue(all(step.env is None for step in steps))

    def test_aux_native_builds_its_own_project_with_the_same_tools(self):
        with mock.patch.object(validate, 'WINDOWS', False), mock.patch.object(validate, 'need'):
            steps = validate.plan_aux_native('2')
        configure = steps[0].argv
        self.assertEqual(configure[configure.index('-S') + 1], 'aux_controller/test/native')
        self.assertEqual(configure[configure.index('-B') + 1], 'aux_controller/test/native/build')


class GuideToolchainTest(unittest.TestCase):
    def test_guide_requires_node_npm_and_installed_modules(self):
        with mock.patch.object(validate, 'need_yaml'), \
                mock.patch.object(validate, 'need') as need, \
                mock.patch.object(validate.Path, 'is_dir', return_value=True):
            steps = validate.plan_guide('2')
        need.assert_called_once_with('node', 'npm')
        self.assertEqual([step.title for step in steps], [
            'guide unit tests',
            'build Astro guide and search',
            'check the built guide',
        ])

    def test_guide_reports_unavailable_when_node_modules_missing(self):
        with mock.patch.object(validate, 'need_yaml'), \
                mock.patch.object(validate, 'need'), \
                mock.patch.object(validate.Path, 'is_dir', return_value=False):
            with self.assertRaisesRegex(validate.Unavailable, 'npm --prefix guide ci'):
                validate.plan_guide('2')


class FingerprintTest(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.root = Path(folder.name)
        for name, value in (('ROOT', self.root), ('CI', False)):
            patch = mock.patch.object(validate, name, value)
            patch.start()
            self.addCleanup(patch.stop)
        self.git('init', '-q')
        (self.root / 'plans').mkdir()
        for name in ('a.cpp', 'README.md', 'plans/status.md'):
            (self.root / name).write_text('first')
        self.code = validate.Check('code', '', None)
        self.docs = validate.Check('docs', '', None, reads_docs=True)

    def git(self, *args):
        subprocess.run(['git', '-c', 'user.name=test', '-c', 'user.email=test@example.com', *args],
                       cwd=self.root, check=True, capture_output=True)

    def prints(self):
        return validate.fingerprint(self.code), validate.fingerprint(self.docs)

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
        self.assertEqual(validate.fingerprint(self.code), code)
        self.assertNotEqual(validate.fingerprint(self.docs), docs)
        (self.root / 'a.cpp').write_text('second')
        self.assertNotEqual(validate.fingerprint(self.code), code)

    def test_a_new_or_deleted_file_changes_it(self):
        self.git('add', '.')
        self.git('commit', '-q', '-m', 'first')
        code = validate.fingerprint(self.code)
        (self.root / 'b.cpp').write_text('new')
        added = validate.fingerprint(self.code)
        self.assertNotEqual(added, code)
        (self.root / 'b.cpp').unlink()
        (self.root / 'a.cpp').unlink()
        self.assertNotIn(validate.fingerprint(self.code), (code, added))

    def test_scoped_inputs_ignore_unrelated_subsystems_and_respect_excludes(self):
        (self.root / 'firmware/main').mkdir(parents=True)
        (self.root / 'firmware/test').mkdir(parents=True)
        (self.root / 'host/gui').mkdir(parents=True)
        (self.root / 'firmware/main/app.cpp').write_text('v1')
        (self.root / 'firmware/test/t.cpp').write_text('v1')
        (self.root / 'host/gui/main.cpp').write_text('v1')
        fw = validate.Check('fw', '', None, inputs=('firmware', ':(exclude)firmware/test'))
        gui = validate.Check('gui', '', None, inputs=('host/gui',))
        fw0, gui0 = validate.fingerprint(fw), validate.fingerprint(gui)
        (self.root / 'host/gui/main.cpp').write_text('v2')
        self.assertEqual(validate.fingerprint(fw), fw0)
        self.assertNotEqual(validate.fingerprint(gui), gui0)
        (self.root / 'firmware/test/t.cpp').write_text('v2')
        self.assertEqual(validate.fingerprint(fw), fw0)
        (self.root / 'firmware/main/app.cpp').write_text('v2')
        self.assertNotEqual(validate.fingerprint(fw), fw0)

    def test_wsl_cache_env_exports_shared_cache_paths(self):
        env = validate.wsl_cache_env({'WSLENV': 'EXISTING'}, '/home/user')
        self.assertEqual(env['CCACHE_DIR'], '/home/user/.cache/drivelink/ccache')
        self.assertEqual(env['CCACHE_NOHASHDIR'], '1')
        self.assertTrue(env['DRIVELINK_DEPS_CACHE'].startswith('/home/user/.cache/drivelink/deps-'))
        wsl_vars = env['WSLENV'].split(':')
        self.assertEqual(wsl_vars[0], 'EXISTING')
        for name in ('CCACHE_DIR', 'CCACHE_NOHASHDIR', 'DRIVELINK_DEPS_CACHE'):
            self.assertIn(name, wsl_vars)

    def test_fw_version_matches_controls_reconfigure(self):
        desc = self.root / 'firmware/build/project_description.json'
        desc.parent.mkdir(parents=True)
        desc.write_text(json.dumps({'project_version': '0.1.1+g1234567'}), encoding='utf-8')
        fake_version = mock.Mock(full=mock.Mock(return_value='0.1.1+g1234567'))
        with mock.patch.dict(sys.modules, {'version': fake_version}):
            self.assertTrue(validate.fw_version_matches())
            fake_version.full.return_value = '0.1.1+g9999999'
            self.assertFalse(validate.fw_version_matches())
            with mock.patch.object(validate, 'CI', True):
                fake_version.full.return_value = '0.1.1+g1234567'
                self.assertFalse(validate.fw_version_matches())


class AffectedTest(unittest.TestCase):
    """--affected: the real CHECKS against a scratch repository's commits."""
    FILES = ('firmware/main/app.cpp', 'firmware/components/core/core.cpp', 'protocol/frame.h',
             'protocol/defs/core.yaml', 'host/gui/main.cpp', 'host/ros/node.cpp', 'docs/development.md',
             'guide/index.md', 'plans/status.md', '.claude/skill.md', '.github/workflows/ci.yml',
             'tools/validate.py', 'README.md', 'host/test/installed_packages_smoke.py',
             'aux_controller/common/src/channel_bank.cpp', 'aux_controller/test/native/test_x.cpp',
             'aux_controller/test/support/src/fake_bus.cpp', 'aux_controller/targets/esp32s3/main/app_main.cpp',
             'firmware/components/motor_hal/src/esp_motor.cpp', 'firmware/components/core/src/core.cpp')
    EVERYTHING = [check.name for check in validate.CHECKS]

    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.root = Path(folder.name)
        patch = mock.patch.object(validate, 'ROOT', self.root)
        patch.start()
        self.addCleanup(patch.stop)
        self.git('init', '-q')
        for name in self.FILES:
            (self.root / name).parent.mkdir(parents=True, exist_ok=True)
            (self.root / name).write_text('v1')
        self.git('add', '.')
        self.git('commit', '-q', '-m', 'base')
        self.git('tag', 'base')

    def git(self, *args):
        subprocess.run(['git', '-c', 'user.name=test', '-c', 'user.email=test@example.com', *args],
                       cwd=self.root, check=True, capture_output=True)

    def change(self, *names):
        for name in names:
            (self.root / name).write_text('v2')
        self.git('commit', '-q', '-am', 'change')
        checks, own, reason = validate.affected('base')
        return checks, validate.ci_jobs(checks, own), reason

    def running(self, jobs):
        return {job for job, on in jobs.items() if on}

    def test_plans_and_skills_select_nothing(self):
        checks, jobs, _ = self.change('plans/status.md', '.claude/skill.md')
        self.assertEqual(checks, [])
        self.assertEqual(self.running(jobs), set())

    def test_docs_select_only_gen(self):
        checks, jobs, _ = self.change('docs/development.md', 'README.md')
        self.assertEqual(checks, ['gen'])
        self.assertEqual(self.running(jobs), {'native-tests'})

    def test_firmware_app_selects_the_firmware_builds(self):
        checks, jobs, _ = self.change('firmware/main/app.cpp')
        self.assertEqual(checks, ['gen', 'fw', 'fw-nolog', 'fw-package'])
        self.assertEqual(self.running(jobs), {'native-tests', 'firmware', 'firmware-package'})

    def test_firmware_components_reach_native_host_and_firmware(self):
        checks, _, _ = self.change('firmware/components/core/core.cpp')
        for name in ('native', 'host-win', 'host-linux', 'agent', 'fw', 'fw-hil-app', 'fw-package'):
            self.assertIn(name, checks)
        self.assertNotIn('guide', checks)
        self.assertNotIn('ros-deb', checks)

    def test_aux_native_tests_select_only_aux_native(self):
        checks, jobs, _ = self.change('aux_controller/test/native/test_x.cpp')
        self.assertEqual(checks, ['gen', 'aux-native'])
        self.assertEqual(self.running(jobs), {'native-tests'})

    def test_aux_test_support_also_selects_native(self):
        # DriveLink's aux link node is tested against the aux test harness in
        # native.
        checks, _, _ = self.change('aux_controller/test/support/src/fake_bus.cpp')
        self.assertEqual(checks, ['gen', 'native', 'aux-native'])

    def test_aux_s3_target_selects_its_build_and_aux_native(self):
        # aux-native tests the S3 board files and pure helpers.
        checks, jobs, _ = self.change('aux_controller/targets/esp32s3/main/app_main.cpp')
        self.assertEqual(checks, ['gen', 'aux-native', 'aux-s3'])
        self.assertEqual(self.running(jobs), {'native-tests', 'aux-s3'})

    def test_firmware_hals_select_the_aux_s3_build(self):
        checks, _, _ = self.change('firmware/components/motor_hal/src/esp_motor.cpp')
        self.assertIn('aux-s3', checks)
        self.assertIn('fw', checks)

    def test_other_firmware_components_skip_the_aux_s3_build(self):
        checks, _, _ = self.change('firmware/components/core/src/core.cpp')
        self.assertNotIn('aux-s3', checks)

    def test_aux_common_also_selects_the_checks_that_build_vdev(self):
        # vdev's bus.sim builds the aux common code (aux controller Phase 5b),
        # and the S3 aux target builds it too.
        checks, jobs, _ = self.change('aux_controller/common/src/channel_bank.cpp')
        self.assertEqual(checks, ['gen', 'native', 'aux-native', 'host-win', 'installer', 'host-linux', 'agent',
                                  'deb', 'apt-repo', 'ros', 'ros-jazzy', 'ros-deb-install', 'aux-s3'])
        self.assertNotIn('fw', checks)
        self.assertIn('native-tests', self.running(jobs))
        self.assertIn('host-windows-tests', self.running(jobs))
        self.assertIn('aux-s3', self.running(jobs))

    def test_protocol_selects_everything_but_the_guide(self):
        checks, _, _ = self.change('protocol/frame.h')
        self.assertEqual(checks, [name for name in self.EVERYTHING if name != 'guide'])

    def test_protocol_definitions_also_select_the_guide(self):
        checks, _, _ = self.change('protocol/defs/core.yaml')
        self.assertEqual(checks, self.EVERYTHING)

    def test_gui_selects_the_host_builds_and_packages_only(self):
        checks, jobs, _ = self.change('host/gui/main.cpp')
        self.assertEqual(checks, ['gen', 'host-win', 'installer', 'host-linux', 'deb', 'apt-repo',
                                  'ros-deb-install'])
        self.assertFalse(jobs['agent'])
        self.assertFalse(jobs['firmware'])
        self.assertTrue(jobs['linux-install'])

    def test_ros_selects_the_ros_checks(self):
        checks, _, _ = self.change('host/ros/node.cpp')
        self.assertEqual(checks, ['gen', 'ros', 'ros-jazzy', 'ros-deb', 'ros-deb-install'])

    def test_the_workflow_or_validate_py_select_everything(self):
        for name in ('.github/workflows/ci.yml', 'tools/validate.py'):
            with self.subTest(name):
                checks, jobs, reason = self.change(name)
                self.assertEqual(checks, self.EVERYTHING)
                self.assertIn('every check', reason)
                self.assertTrue(all(jobs.values()))
                self.git('reset', '-q', '--hard', 'base')

    def test_a_job_s_own_inputs_select_it_and_its_needs(self):
        checks, jobs, _ = self.change('host/test/installed_packages_smoke.py')
        self.assertNotIn('deb', checks)  # the deb check excludes host/test
        self.assertTrue(jobs['linux-install'])
        self.assertTrue(jobs['linux-package'])

    def test_a_job_pulls_in_the_jobs_it_needs(self):
        checks, jobs, _ = self.change('guide/index.md')
        self.assertEqual(checks, ['gen', 'guide'])
        self.assertEqual(self.running(jobs), {'native-tests', 'guide-preview', 'host-linux-tests',
                                              'firmware-package', 'apt-repo', 'linux-package', 'ros-deb'})

    def test_only_commits_count(self):
        (self.root / 'firmware/main/app.cpp').write_text('uncommitted')
        self.assertEqual(validate.affected('base')[0], [])

    def test_changes_on_the_base_after_the_fork_do_not_count(self):
        self.git('checkout', '-q', '-b', 'topic')
        self.change('docs/development.md')
        self.git('checkout', '-q', '-B', 'main', 'base')
        self.change('firmware/main/app.cpp')
        self.git('checkout', '-q', 'topic')
        self.assertEqual(validate.affected('main')[0], ['gen'])

    def test_no_revision_or_a_git_error_selects_everything(self):
        self.assertEqual(validate.affected(None)[0], self.EVERYTHING)
        checks, _, reason = validate.affected('no-such-revision')
        self.assertEqual(checks, self.EVERYTHING)
        self.assertIn('git diff failed', reason)

    def test_the_cli_prints_one_json_line(self):
        self.change('firmware/main/app.cpp')
        out, err = ReportTest.Output(), io.StringIO()
        with mock.patch('sys.stdout', out), mock.patch('sys.stderr', err):
            self.assertEqual(validate.main(['--affected', 'base']), 0)
        result = json.loads(out.getvalue())
        self.assertEqual(result['checks'], ['gen', 'fw', 'fw-nolog', 'fw-package'])
        self.assertTrue(result['jobs']['firmware'])
        self.assertFalse(result['jobs']['agent'])
        self.assertIn('Affected checks', err.getvalue())


class CiJobsTest(unittest.TestCase):
    """CI_JOBS against .github/workflows/ci.yml, so the table and the jobs cannot drift."""
    TAG_ONLY = "startsWith(github.ref, 'refs/tags/v')"

    @classmethod
    def setUpClass(cls):
        try:
            import yaml
        except ImportError:
            raise unittest.SkipTest('PyYAML is missing') from None
        workflow = validate.ROOT / '.github/workflows/ci.yml'
        cls.jobs = yaml.safe_load(workflow.read_text(encoding='utf-8'))['jobs']
        cls.filtered = {job: spec for job, spec in cls.jobs.items()
                        if job != 'changes' and cls.TAG_ONLY not in str(spec.get('if', ''))}

    @staticmethod
    def needs(spec):
        needs = spec.get('needs', [])
        return [needs] if isinstance(needs, str) else list(needs)

    def validated_checks(self, spec):
        """The checks the job's steps pass to `validate.py --only`, matrix values expanded."""
        include = spec.get('strategy', {}).get('matrix', {}).get('include', [])
        found = set()
        for step in spec.get('steps', []):
            for line in str(step.get('run', '')).splitlines():
                _, sep, rest = line.partition('validate.py --only ')
                if not sep:
                    continue
                for word in rest.split():
                    if word == '${{':
                        continue
                    if word.startswith('matrix.'):
                        found.update(entry[word.removeprefix('matrix.')] for entry in include)
                    elif word != '}}':
                        found.add(word)
        return found

    def test_every_filtered_job_is_in_the_table(self):
        self.assertEqual(set(self.filtered), set(validate.CI_JOBS))

    def test_needs_match_and_start_with_changes(self):
        for job, spec in self.filtered.items():
            with self.subTest(job):
                self.assertIn('changes', self.needs(spec))
                self.assertEqual(set(self.needs(spec)) - {'changes'}, set(validate.CI_JOBS[job].needs))

    def test_each_job_is_gated_on_its_flag(self):
        for job, spec in self.filtered.items():
            with self.subTest(job):
                self.assertEqual(spec.get('if'), f"fromJSON(needs.changes.outputs.run).jobs['{job}']")

    def test_the_table_names_the_checks_each_job_runs(self):
        for job, spec in self.filtered.items():
            with self.subTest(job):
                expected = set(validate.CI_JOBS[job].checks)
                found = self.validated_checks(spec)
                if not found:  # a job that tests what a job it needs built
                    found = {name for need in validate.CI_JOBS[job].needs
                             for name in validate.CI_JOBS[need].checks}
                self.assertEqual(found, expected)

    def test_a_job_s_own_inputs_are_what_its_steps_run(self):
        for job, spec in validate.CI_JOBS.items():
            script = '\n'.join(str(step.get('run', '')) for step in self.jobs[job]['steps'])
            for path in spec.inputs:
                with self.subTest(job=job, path=path):
                    self.assertIn(path, script)
                    self.assertTrue((validate.ROOT / path).is_file())

    def test_every_check_but_the_local_only_one_runs_in_ci(self):
        in_ci = {name for spec in validate.CI_JOBS.values() for name in spec.checks}
        self.assertEqual(in_ci, {check.name for check in validate.CHECKS} - {'ros-jazzy'})

    def test_the_changes_job_filters_only_prs_into_aux_controller(self):
        changes = self.jobs['changes']
        self.assertIn('run', changes['outputs'])
        script = '\n'.join(str(step.get('run', '')) for step in changes['steps'])
        self.assertIn('aux_controller', script)
        self.assertIn('--affected', script)
        for job, spec in self.jobs.items():
            if self.TAG_ONLY in str(spec.get('if', '')):
                self.assertNotIn('changes', self.needs(spec), job)


class RunTest(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.out = Path(folder.name)
        patch = mock.patch.object(validate, 'OUT', self.out)
        patch.start()
        self.addCleanup(patch.stop)
        self.build = self.out / 'build'
        self.build.mkdir()
        (self.build / 'old.obj').write_text('compiled earlier')
        self.check = validate.Check('demo', '', None, build_dir=self.build)

    def run_python(self, code, previous):
        step = validate.Step('compile', [sys.executable, '-c', code], cwd=self.out, warning_free=True)
        return validate.run_check(self.check, [step], previous, verbose=False)

    # A stand-in compiler that crashes while `flag` does not exist yet.
    CRASH = ("import pathlib, sys; flag = pathlib.Path('crashed')\n"
             "if {always} or not flag.exists():\n"
             "    flag.touch(); print('x.c:7:1: internal compiler error: Segmentation fault'); sys.exit(1)\n"
             "print('linked')")

    def test_a_compiler_crash_is_retried_once_and_reported(self):
        self.assertTrue(self.run_python(self.CRASH.format(always=False), {}))
        log = (self.out / 'demo.log').read_text()
        self.assertIn('running this step once more', log)
        self.assertIn('linked', log)

    def test_a_compiler_crash_that_repeats_fails(self):
        with self.assertRaises(validate.Failed) as caught:
            self.run_python(self.CRASH.format(always=True), {})
        crashes = [line for line in (self.out / 'demo.log').read_text().splitlines()
                   if line.startswith('x.c:7:1: internal compiler error')]
        self.assertEqual(len(crashes), 2)
        self.assertFalse(caught.exception.warned)

    def test_a_run_without_a_crash_reports_no_retry(self):
        self.assertFalse(self.run_python("print('ok')", {}))

    def test_a_warning_fails_the_step_and_marks_the_run(self):
        with self.assertRaises(validate.Failed) as caught:
            self.run_python("print('a.c:1:2: warning: unused variable')", {})
        self.assertTrue(caught.exception.warned)
        self.assertIn('a.c:1:2', caught.exception.detail)
        self.assertIn('a.c:1:2', (self.out / 'demo.log').read_text())

    def test_the_run_after_a_warning_starts_from_an_empty_build_dir(self):
        self.run_python("print('ok')", {'result': 'fail', 'warned': True})
        self.assertFalse(self.build.exists())

    def test_other_runs_keep_the_build_dir(self):
        self.run_python("print('ok')", {'result': 'fail', 'warned': False})
        self.assertTrue((self.build / 'old.obj').exists())

    def test_a_failing_command_reports_the_end_of_its_output(self):
        with self.assertRaises(validate.Failed) as caught:
            self.run_python("import sys; print('boom'); sys.exit(3)", {})
        self.assertFalse(caught.exception.warned)
        self.assertIn('exit 3', str(caught.exception))
        self.assertIn('boom', caught.exception.detail)

    def test_exit_does_not_wait_for_a_descendant_holding_stdout(self):
        code = ("import subprocess, sys; "
                "child = subprocess.Popen([sys.executable, '-c', 'import time; time.sleep(20)']); "
                "print('CHILD', child.pid, flush=True); print('failed', end='', flush=True); sys.exit(3)")
        started = time.monotonic()
        try:
            with self.assertRaises(validate.Failed) as caught:
                self.run_python(code, {})
            self.assertIn('failed', caught.exception.detail)
            self.assertLess(time.monotonic() - started, 5)
        finally:
            for line in (self.out / 'demo.log').read_text().splitlines():
                if line.startswith('CHILD '):
                    child_pid = int(line.split()[1])
                    if os.name == 'nt':
                        # TerminateProcess is asynchronous. Retain a waitable
                        # handle until the child releases its working directory.
                        kernel = ctypes.WinDLL('kernel32', use_last_error=True)
                        kernel.OpenProcess.restype = ctypes.c_void_p
                        kernel.TerminateProcess.argtypes = [ctypes.c_void_p, ctypes.c_uint]
                        kernel.WaitForSingleObject.argtypes = [ctypes.c_void_p, ctypes.c_uint]
                        kernel.CloseHandle.argtypes = [ctypes.c_void_p]
                        child = kernel.OpenProcess(0x100001, False, child_pid)
                        if not child:
                            if ctypes.get_last_error() == 87:  # already exited
                                continue
                            raise ctypes.WinError(ctypes.get_last_error())
                        try:
                            if not kernel.TerminateProcess(child, 1):
                                error = ctypes.get_last_error()
                                if kernel.WaitForSingleObject(child, 0) != 0:
                                    raise ctypes.WinError(error)
                            self.assertEqual(kernel.WaitForSingleObject(child, 5000), 0)
                        finally:
                            kernel.CloseHandle(child)
                        continue
                    try:
                        os.kill(child_pid, signal.SIGTERM)
                    except ProcessLookupError:
                        pass


class ReportTest(unittest.TestCase):
    """Exercise reports through main without real builds or hardware."""

    class Output(io.StringIO):
        def reconfigure(self, **kwargs):
            pass

    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.out = Path(folder.name)
        self.source = {'revision': 'a' * 40, 'dirty': False}
        self.checks = [validate.Check(name, '', mock.Mock(return_value=[]))
                       for name in ('gen', 'native')]
        patches = {
            'OUT': self.out, 'WINDOWS': False, 'GROUPS': False,
            'CHECKS': self.checks, 'revision': mock.Mock(return_value='aaaaaaa'),
            'source_snapshot': mock.Mock(side_effect=lambda: dict(self.source)),
            'fingerprint': mock.Mock(return_value='input-hash'),
            'run_check': mock.Mock(side_effect=self.execute),
        }
        for name, value in patches.items():
            patch = mock.patch.object(validate, name, value)
            patch.start()
            self.addCleanup(patch.stop)

    def execute(self, check, steps, previous, verbose):
        (self.out / f'{check.name}.log').write_text('check output')
        return False

    def run_main(self, *args):
        with mock.patch.object(sys, 'stdout', self.Output()) as output:
            code = validate.main(list(args) or ['full'])
        self.output = output.getvalue()
        report = json.loads((self.out / 'summary.json').read_text())
        return code, report

    def test_full_pass_has_sources_timings_logs_and_persisted_execution(self):
        code, report = self.run_main()
        self.assertEqual(code, 0)
        self.assertEqual(report['schema_version'], 1)
        self.assertEqual(report['source'], self.source)
        self.assertEqual(report['status'], 'passed')
        self.assertTrue(report['full_gate_passed'])
        self.assertEqual(report['omitted_checks'], [])
        self.assertEqual(report['hardware_status'], 'not_run')
        self.assertLessEqual(report['started_at'], report['finished_at'])
        state = json.loads((self.out / 'state.json').read_text())
        for record in report['checks']:
            self.assertEqual(record['status'], 'passed')
            self.assertEqual(record['input_fingerprint'], 'input-hash')
            self.assertGreaterEqual(record['duration_seconds'], 0)
            self.assertTrue(Path(record['log_path']).is_absolute())
            self.assertTrue(Path(record['log_path']).is_file())
            self.assertEqual(record['execution']['source'], self.source)
            self.assertEqual(state[record['name']]['execution'], record['execution'])
            self.assertFalse(record['compiler_crash_retried'])
        self.assertIn('Result: PASS', self.output)
        summary_output = ''.join(line for line in self.output.splitlines(keepends=True)
                                 if not line.rstrip().endswith('running...'))
        self.assertEqual((self.out / 'summary.txt').read_text(), summary_output)

    def test_reuse_keeps_original_provenance_separate_from_current_revision(self):
        _, original = self.run_main()
        self.source = {'revision': 'b' * 40, 'dirty': True}
        validate.run_check.reset_mock()
        _, reused = self.run_main()
        self.assertEqual(reused['source'], self.source)
        self.assertTrue(reused['full_gate_passed'])
        validate.run_check.assert_not_called()
        for before, after in zip(original['checks'], reused['checks']):
            self.assertEqual(after['status'], 'reused')
            self.assertEqual(after['execution'], before['execution'])
            self.assertIsNone(after['duration_seconds'])
            self.assertEqual(after['log_path'], before['log_path'])
        self.assertIn('pass (unchanged)', self.output)

    def test_legacy_cache_reuses_with_unknown_provenance_and_no_stale_log_claim(self):
        (self.out / 'state.json').write_text(json.dumps({
            'gen': {'result': 'pass', 'fingerprint': 'input-hash'}}))
        code, report = self.run_main('--only', 'gen')
        self.assertEqual(code, 0)
        self.assertFalse(report['full_gate_passed'])
        self.assertEqual(report['omitted_checks'], ['native'])
        record = report['checks'][0]
        self.assertEqual(record['status'], 'reused')
        self.assertIsNone(record['execution'])
        self.assertIsNone(record['log_path'])
        self.assertEqual(report['checks'][1]['status'], 'not_selected')
        validate.run_check.assert_not_called()

    def test_fail_fast_distinguishes_failure_from_unexecuted_checks(self):
        def fail(check, *args):
            (self.out / f'{check.name}.log').write_text('boom')
            raise validate.Failed('compile failed (exit 3)', 'boom', warned=True)
        validate.run_check.side_effect = fail
        code, report = self.run_main('full', '--fail-fast')
        self.assertEqual(code, 1)
        self.assertEqual(report['status'], 'failed')
        self.assertFalse(report['full_gate_passed'])
        failure, skipped = report['checks']
        self.assertEqual(failure['status'], 'failed')
        self.assertEqual(failure['failure_reason'], 'compile failed (exit 3)')
        self.assertEqual(failure['diagnostic_excerpt'], 'boom')
        self.assertIsNotNone(failure['execution'])
        self.assertTrue(Path(failure['log_path']).is_file())
        self.assertEqual(skipped['status'], 'skipped_after_failure')
        self.assertIsNone(skipped['log_path'])
        self.assertIsNone(skipped['execution'])
        self.assertEqual(validate.run_check.call_count, 1)
        state = json.loads((self.out / 'state.json').read_text())
        self.assertTrue(state['gen']['warned'])
        self.assertNotIn('native', state)

    def test_unavailable_does_not_claim_an_old_log_or_prevent_other_checks(self):
        self.checks[0].plan.side_effect = validate.Unavailable('PyYAML missing')
        (self.out / 'gen.log').write_text('old success')
        code, report = self.run_main()
        self.assertEqual(code, 1)
        self.assertFalse(report['full_gate_passed'])
        record = report['checks'][0]
        self.assertEqual(record['status'], 'unavailable')
        self.assertEqual(record['failure_reason'], 'PyYAML missing')
        self.assertIsNone(record['execution'])
        self.assertIsNone(record['log_path'])
        self.assertIsNone(record['duration_seconds'])
        self.assertEqual(report['checks'][1]['status'], 'passed')

    def test_skip_cannot_claim_full_gate(self):
        code, report = self.run_main('full', '--skip', 'native')
        self.assertEqual(code, 0)
        self.assertFalse(report['full_gate_passed'])
        self.assertEqual(report['request']['skip'], ['native'])
        self.assertEqual(report['checks'][1]['status'], 'not_selected')

    def test_force_refreshes_execution_and_reports_compiler_retry(self):
        self.run_main()
        self.source['revision'] = 'b' * 40
        validate.run_check.side_effect = None
        validate.run_check.return_value = True
        _, report = self.run_main('full', '--force')
        for record in report['checks']:
            self.assertEqual(record['status'], 'passed')
            self.assertEqual(record['execution']['source'], self.source)
            self.assertTrue(record['compiler_crash_retried'])
        _, reused = self.run_main()
        self.assertTrue(reused['checks'][0]['compiler_crash_retried'])

    def test_unknown_fingerprints_are_null_and_never_reused(self):
        validate.fingerprint.return_value = None
        self.run_main()
        validate.run_check.reset_mock()
        _, report = self.run_main()
        self.assertEqual(validate.run_check.call_count, 2)
        self.assertIsNone(report['checks'][0]['input_fingerprint'])
        self.assertEqual(report['checks'][0]['status'], 'passed')

    def test_failed_atomic_publish_keeps_previous_report_and_cleans_temporary(self):
        self.run_main()
        previous = (self.out / 'summary.json').read_bytes()
        with mock.patch.object(validate.os, 'replace', side_effect=OSError('cannot replace')):
            with self.assertRaises(OSError):
                validate.write_report({'new': 'report'})
        self.assertEqual((self.out / 'summary.json').read_bytes(), previous)
        self.assertEqual(list(self.out.glob('summary-*.tmp')), [])


if __name__ == '__main__':
    unittest.main()
