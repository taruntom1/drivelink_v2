"""Tests for check selection, env parsing, and toolchain planners."""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest
from unittest import mock

from ._helpers import _path  # noqa: F401
from validation import checks, config, plans, runner, toolchains


class SelectTest(unittest.TestCase):
    def test_quick_is_the_fast_checks_for_this_os(self):
        self.assertEqual(checks.select('quick', None, None, windows=True)[0],
                         ['gen', 'hil-unit', 'native', 'aux-native', 'host-win'])
        self.assertEqual(checks.select('quick', None, None, windows=False)[0],
                         ['gen', 'hil-unit', 'native', 'aux-native', 'host-linux', 'agent'])

    def test_full_is_every_check_of_this_os(self):
        chosen, left_out = checks.select('full', None, None, windows=True)
        self.assertEqual(chosen, [check.name for check in checks.CHECKS])
        self.assertEqual(left_out, [])
        self.assertNotIn('host-win', checks.select('full', None, None, windows=False)[0])

    def test_only_and_skip_keep_the_run_order_and_report_the_rest(self):
        chosen, left_out = checks.select('quick', ['fw-s3', 'gen'], None, windows=True)
        self.assertEqual(chosen, ['gen', 'fw-s3'])
        self.assertIn('fw-s3-hil-app', left_out)
        chosen, left_out = checks.select('full', None, ['host-linux'], windows=True)
        self.assertNotIn('host-linux', chosen)
        self.assertEqual(left_out, ['host-linux'])

    def test_an_unknown_or_foreign_check_is_an_error(self):
        with self.assertRaises(SystemExit):
            checks.select('full', ['nope'], None)
        with self.assertRaises(SystemExit):
            checks.select('full', ['host-win'], None, windows=False)


class ParsingTest(unittest.TestCase):
    def test_warning_lines_match_what_ci_grepped(self):
        output = ('main.cpp:3:9: warning: unused variable [-Wunused-variable]\n'
                  'CMake Warning at CMakeLists.txt:4 (message):\n'
                  '[12/40] Building CXX object main.cpp.obj\n')
        self.assertEqual(runner.warning_lines(output),
                         ['main.cpp:3:9: warning: unused variable [-Wunused-variable]'])

    def test_parse_env_reads_only_what_follows_the_marker(self):
        env = toolchains.parse_env('noise=1\n--m--\nPath=C:\\a;C:\\b\nIDF_PATH=C:\\idf\nA=b=c\n', '--m--')
        self.assertEqual(env, {'PATH': 'C:\\a;C:\\b', 'IDF_PATH': 'C:\\idf', 'A': 'b=c'})


class HostWindowsToolchainTest(unittest.TestCase):
    def plan(self, version):
        result = subprocess.CompletedProcess([], 0, stdout=version + '\n', stderr='')
        with mock.patch.object(Path, 'is_dir', return_value=True), \
                mock.patch.object(plans.subprocess, 'run', return_value=result) as run, \
                mock.patch.dict(os.environ, {'PATH': 'C:/Strawberry/c/bin'}):
            steps = plans.plan_host_win('2')
            self.assertEqual(run.call_args.args[0][0], str(config.QT_DIRS[0] / 'g++.exe'))
            return steps

    def test_selected_qt_compiler_and_runtime_precede_runner_tools(self):
        steps = self.plan('13.1.0')
        path = steps[0].env['PATH'].split(';')
        self.assertEqual(path[:3], list(map(str, config.QT_DIRS)))
        self.assertEqual(steps[0].argv, ['cmake', '--preset', 'windows-mingw'])
        self.assertEqual(steps[-1].title, 'installed packages')

    def test_ctest_jobs_is_capped_and_honors_low_jobs(self):
        self.assertEqual(toolchains.ctest_jobs('1'), '1')
        self.assertEqual(toolchains.ctest_jobs('3'), '3')
        self.assertEqual(toolchains.ctest_jobs('16'), '4')
        self.assertEqual(toolchains.ctest_jobs('16', cap=2), '2')

    def test_windows_ctest_runs_serially_with_parallel_build_jobs(self):
        result = subprocess.CompletedProcess([], 0, stdout='13.1.0\n', stderr='')
        with mock.patch.object(Path, 'is_dir', return_value=True), \
                mock.patch.object(plans.subprocess, 'run', return_value=result):
            steps = plans.plan_host_win('16')
        self.assertEqual(steps[1].argv[-2:], ['--parallel', '16'])
        self.assertEqual(steps[2].argv[steps[2].argv.index('--parallel') + 1], '1')

    def test_other_mingw_versions_are_refused(self):
        for version in ('12.2.0', '15.1.0', ''):
            with self.subTest(version=version), self.assertRaises(config.Unavailable):
                self.plan(version)

    def test_a_missing_or_broken_compiler_reports_a_missing_prerequisite(self):
        for error in (FileNotFoundError('missing compiler'), subprocess.CalledProcessError(1, 'g++')):
            with self.subTest(error=error), \
                    mock.patch.object(Path, 'is_dir', return_value=True), \
                    mock.patch.object(plans.subprocess, 'run', side_effect=error), \
                    self.assertRaises(config.Unavailable):
                plans.plan_host_win('2')


class NativeToolchainTest(unittest.TestCase):
    def windows_plan(self, missing=None):
        def exists(path):
            return path.name != missing

        with mock.patch.object(config, 'WINDOWS', True), \
                mock.patch.object(toolchains, 'need_yaml'), \
                mock.patch.object(Path, 'is_file', exists), \
                mock.patch.dict(os.environ, {'PATH': 'C:/Strawberry/c/bin'}):
            return plans.plan_native('2')

    def test_windows_ignores_strawberry_and_keeps_ucrt_runtime_first(self):
        steps = self.windows_plan()
        configure = steps[0]
        self.assertEqual(configure.argv[0], (config.QT_DIRS[1] / 'cmake.exe').as_posix())
        self.assertIn('-DCMAKE_C_COMPILER=' + (config.UCRT_BIN / 'gcc.exe').as_posix(),
                      configure.argv)
        self.assertIn('-DCMAKE_CXX_COMPILER=' + (config.UCRT_BIN / 'g++.exe').as_posix(),
                      configure.argv)
        self.assertIn('-DCMAKE_MAKE_PROGRAM=' + (config.QT_DIRS[2] / 'ninja.exe').as_posix(),
                      configure.argv)
        build = configure.argv[configure.argv.index('-B') + 1]
        self.assertEqual(build, 'firmware/test/native/build/ucrt64')
        for step in steps:
            self.assertIn(build, step.argv)
            self.assertEqual(step.env['PATH'].split(';')[0], str(config.UCRT_BIN))
        self.assertEqual(steps[2].argv[0], (config.QT_DIRS[1] / 'ctest.exe').as_posix())

    def test_missing_windows_tool_never_falls_back_to_path(self):
        for tool in ('gcc.exe', 'g++.exe', 'cmake.exe', 'ctest.exe', 'ninja.exe'):
            with self.subTest(tool=tool):
                with self.assertRaises(config.Unavailable) as error:
                    self.windows_plan(missing=tool)
                self.assertIn(tool, str(error.exception))

    def test_linux_keeps_native_tools_and_build_directory(self):
        with mock.patch.object(config, 'WINDOWS', False), \
                mock.patch.object(toolchains, 'need_yaml'), \
                mock.patch.object(toolchains, 'need') as need, \
                mock.patch.object(toolchains, 'find_ccache', return_value='/usr/bin/ccache'), \
                mock.patch.dict(os.environ, {'HOME': '/home/u', 'PATH': '/usr/bin'}, clear=True):
            steps = plans.plan_native('2')
        need.assert_called_once_with('cmake', 'ctest', 'ninja', 'gcc', 'g++')
        self.assertIn('firmware/test/native/build', steps[0].argv)
        for step in steps:
            self.assertEqual(step.env['CMAKE_CXX_COMPILER_LAUNCHER'], '/usr/bin/ccache')
            self.assertEqual(step.env['CCACHE_DIR'], '/home/u/.cache/drivelink/ccache')
            self.assertEqual(step.env['CCACHE_NOHASHDIR'], '1')

    def test_aux_native_builds_its_own_project_with_the_same_tools(self):
        with mock.patch.object(config, 'WINDOWS', False), mock.patch.object(toolchains, 'need'):
            steps = plans.plan_aux_native('2')
        configure = steps[0].argv
        self.assertEqual(configure[configure.index('-S') + 1], 'aux_controller/test/native')
        self.assertEqual(configure[configure.index('-B') + 1], 'aux_controller/test/native/build')


class ArmToolchainTest(unittest.TestCase):
    def test_windows_requires_pinned_arm_toolchain_and_exact_gcc_version(self):
        with tempfile.TemporaryDirectory() as folder:
            local = Path(folder)
            arm_bin = local / 'drivelink' / 'tools' / f'arm-gnu-toolchain-{config.ARM_TOOLCHAIN_VERSION}' / 'bin'
            arm_bin.mkdir(parents=True)
            (arm_bin / 'arm-none-eabi-gcc.exe').write_bytes(b'')
            good = subprocess.CompletedProcess([], 0, stdout=config.ARM_GCC_VERSION + '\n', stderr='')
            with mock.patch.object(config, 'WINDOWS', True), \
                    mock.patch.object(Path, 'is_file', return_value=True), \
                    mock.patch.object(toolchains.subprocess, 'run', return_value=good), \
                    mock.patch.object(toolchains, 'ccache_env', side_effect=lambda env: env), \
                    mock.patch.dict(os.environ, {'LOCALAPPDATA': str(local), 'PATH': 'C:/Strawberry/c/bin'}):
                steps = plans.plan_fw_h723('4')
            path = steps[0].env['PATH'].split(';')
            self.assertEqual(path[0], str(arm_bin))
            self.assertEqual(path[1], str(config.QT_DIRS[1]))
            self.assertIn(f'-DCMAKE_TOOLCHAIN_FILE={(config.ROOT / "firmware/platforms/stm32/cmake/arm-none-eabi.cmake").as_posix()}',
                          steps[0].argv)
            self.assertTrue(steps[0].warning_free)
            self.assertTrue(steps[1].warning_free)

            bad = subprocess.CompletedProcess([], 0, stdout='13.2.1\n', stderr='')
            with mock.patch.object(config, 'WINDOWS', True), \
                    mock.patch.object(Path, 'is_file', return_value=True), \
                    mock.patch.object(toolchains.subprocess, 'run', return_value=bad), \
                    mock.patch.dict(os.environ, {'LOCALAPPDATA': str(local), 'PATH': ''}):
                with self.assertRaisesRegex(config.Unavailable, config.ARM_GCC_VERSION):
                    toolchains.arm_toolchain_env()

    def test_linux_requires_pinned_arm_toolchain(self):
        with mock.patch.object(config, 'WINDOWS', False), \
                mock.patch.object(toolchains, 'need') as need, \
                mock.patch.object(Path, 'is_file', return_value=False), \
                mock.patch.dict(os.environ, {'PATH': '/usr/bin'}, clear=True):
            with self.assertRaisesRegex(config.Unavailable, 'setup_linux.sh arm'):
                toolchains.arm_toolchain_env()
            need.assert_called_once_with('cmake', 'ninja')


class GuideToolchainTest(unittest.TestCase):
    def test_guide_requires_node_npm_and_installed_modules(self):
        with mock.patch.object(toolchains, 'need_yaml'), \
                mock.patch.object(toolchains, 'need') as need, \
                mock.patch.object(Path, 'is_dir', return_value=True):
            steps = plans.plan_guide('2')
        need.assert_called_once_with('node', 'npm')
        self.assertEqual([step.title for step in steps], [
            'guide unit tests',
            'build Astro guide and search',
            'check the built guide',
        ])

    def test_guide_reports_unavailable_when_node_modules_missing(self):
        with mock.patch.object(toolchains, 'need_yaml'), \
                mock.patch.object(toolchains, 'need'), \
                mock.patch.object(Path, 'is_dir', return_value=False):
            with self.assertRaisesRegex(config.Unavailable, 'npm --prefix guide ci'):
                plans.plan_guide('2')


class AptRepoPlanTest(unittest.TestCase):
    def test_plan_apt_repo_passes_complete_arches_only_in_ci(self):
        for ci, env_arches, expected_tail in (
            (False, '', ['--public-key-out']),
            (True, '', ['--complete']),
            (True, 'amd64', ['--complete', 'amd64']),
            (True, 'amd64,arm64', ['--complete', 'amd64,arm64']),
        ):
            with self.subTest(ci=ci, env_arches=env_arches), \
                    mock.patch.object(config, 'CI', ci), \
                    mock.patch.object(toolchains, 'linux_probe', return_value=None), \
                    mock.patch.object(toolchains, 'need'), \
                    mock.patch.dict(os.environ, {'DRIVELINK_APT_ARCHES': env_arches} if env_arches else {}, clear=True):
                steps = plans.plan_apt_repo('4')
                build_argv = steps[0].argv
                if not ci:
                    self.assertNotIn('--complete', build_argv)
                else:
                    idx = build_argv.index('--complete')
                    self.assertEqual(build_argv[idx:], expected_tail)
