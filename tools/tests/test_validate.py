"""Tests for the pure parts of tools/validate.py."""
from pathlib import Path
import io
import json
import ctypes
import os
import re
import signal
import subprocess
import sys
import tempfile
import threading
import time
import unittest
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import validate  # noqa: E402

REAL_RUN_CHECK = validate.run_check
REAL_RUN_STEP = validate.run_step


class SelectTest(unittest.TestCase):
    def test_quick_is_the_fast_checks_for_this_os(self):
        self.assertEqual(validate.select('quick', None, None, windows=True)[0],
                         ['gen', 'hil-unit', 'native', 'aux-native', 'host-win'])
        self.assertEqual(validate.select('quick', None, None, windows=False)[0],
                         ['gen', 'hil-unit', 'native', 'aux-native', 'host-linux', 'agent'])

    def test_full_is_every_check_of_this_os(self):
        chosen, left_out = validate.select('full', None, None, windows=True)
        self.assertEqual(chosen, [check.name for check in validate.CHECKS])
        self.assertEqual(left_out, [])
        self.assertNotIn('host-win', validate.select('full', None, None, windows=False)[0])

    def test_only_and_skip_keep_the_run_order_and_report_the_rest(self):
        chosen, left_out = validate.select('quick', ['fw-s3', 'gen'], None, windows=True)
        self.assertEqual(chosen, ['gen', 'fw-s3'])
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
                mock.patch.object(validate, 'need') as need, \
                mock.patch.object(validate, 'find_ccache', return_value='/usr/bin/ccache'), \
                mock.patch.dict(validate.os.environ, {'HOME': '/home/u', 'PATH': '/usr/bin'}, clear=True):
            steps = validate.plan_native('2')
        need.assert_called_once_with('cmake', 'ctest', 'ninja', 'gcc', 'g++')
        self.assertIn('firmware/test/native/build', steps[0].argv)
        for step in steps:
            self.assertEqual(step.env['CMAKE_CXX_COMPILER_LAUNCHER'], '/usr/bin/ccache')
            self.assertEqual(step.env['CCACHE_DIR'], '/home/u/.cache/drivelink/ccache')
            self.assertEqual(step.env['CCACHE_NOHASHDIR'], '1')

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
        (self.root / 'firmware/targets/esp32s3/main').mkdir(parents=True)
        (self.root / 'firmware/test').mkdir(parents=True)
        (self.root / 'host/gui').mkdir(parents=True)
        (self.root / 'firmware/targets/esp32s3/main/app.cpp').write_text('v1')
        (self.root / 'firmware/test/t.cpp').write_text('v1')
        (self.root / 'host/gui/main.cpp').write_text('v1')
        fw = validate.Check('fw-s3', '', None, inputs=('firmware', ':(exclude)firmware/test'))
        gui = validate.Check('gui', '', None, inputs=('host/gui',))
        fw0, gui0 = validate.fingerprint(fw), validate.fingerprint(gui)
        (self.root / 'host/gui/main.cpp').write_text('v2')
        self.assertEqual(validate.fingerprint(fw), fw0)
        self.assertNotEqual(validate.fingerprint(gui), gui0)
        (self.root / 'firmware/test/t.cpp').write_text('v2')
        self.assertEqual(validate.fingerprint(fw), fw0)
        (self.root / 'firmware/targets/esp32s3/main/app.cpp').write_text('v2')
        self.assertNotEqual(validate.fingerprint(fw), fw0)

    def test_wsl_cache_env_exports_shared_cache_paths(self):
        with mock.patch.object(validate, 'ROOT', Path('C:/work/wt')):
            env = validate.wsl_cache_env({'WSLENV': 'EXISTING'}, '/home/user',
                                         basedir='/mnt/c/work/wt', ccache='/usr/bin/ccache')
        self.assertEqual(env['CCACHE_DIR'], '/home/user/.cache/drivelink/ccache')
        self.assertEqual(env['CCACHE_BASEDIR'], '/mnt/c/work/wt')
        self.assertEqual(env['CCACHE_NOHASHDIR'], '1')
        self.assertEqual(env['CCACHE_COMPILERCHECK'], 'content')
        self.assertEqual(env['CCACHE_MAXSIZE'], validate.CCACHE_LOCAL_MAXSIZE)
        self.assertEqual(env['CMAKE_C_COMPILER_LAUNCHER'], '/usr/bin/ccache')
        self.assertEqual(env['CMAKE_CXX_COMPILER_LAUNCHER'], '/usr/bin/ccache')
        self.assertTrue(env['DRIVELINK_DEPS_CACHE'].startswith('/home/user/.cache/drivelink/deps-'))
        wsl_vars = env['WSLENV'].split(':')
        self.assertEqual(wsl_vars[0], 'EXISTING')
        for name in ('DRIVELINK_DEPS_CACHE', 'CMAKE_C_COMPILER_LAUNCHER', 'CMAKE_CXX_COMPILER_LAUNCHER',
                     'CCACHE_DIR', 'CCACHE_BASEDIR', 'CCACHE_NOHASHDIR', 'CCACHE_COMPILERCHECK', 'CCACHE_MAXSIZE'):
            self.assertIn(name, wsl_vars)

    def test_wsl_cache_env_ignores_windows_paths_and_handles_missing_ccache(self):
        env = validate.wsl_cache_env(
            {'CCACHE_DIR': r'C:\Users\u\AppData\Local\drivelink\ccache',
             'CCACHE_BASEDIR': r'C:\repo',
             'CMAKE_CXX_COMPILER_LAUNCHER': 'C:/Strawberry/c/bin/ccache.exe'},
            '/home/user', basedir='/mnt/c/repo', ccache='',
        )
        self.assertEqual(env['CCACHE_DISABLE'], '1')
        self.assertIn('CCACHE_DISABLE', env['WSLENV'].split(':'))
        self.assertIn('DRIVELINK_DEPS_CACHE', env['WSLENV'].split(':'))

        env_with_win_override = validate.wsl_cache_env(
            {'CCACHE_DIR': r'C:\win\ccache', 'CCACHE_BASEDIR': r'C:\repo',
             'CMAKE_CXX_COMPILER_LAUNCHER': 'C:/tools/ccache.exe'},
            '/home/user', basedir='/mnt/c/repo', ccache='/usr/bin/ccache',
        )
        self.assertEqual(env_with_win_override['CCACHE_DIR'], '/home/user/.cache/drivelink/ccache')
        self.assertEqual(env_with_win_override['CCACHE_BASEDIR'], '/mnt/c/repo')
        self.assertEqual(env_with_win_override['CMAKE_CXX_COMPILER_LAUNCHER'], '/usr/bin/ccache')

    def test_fw_version_matches_controls_reconfigure(self):
        desc = self.root / 'firmware/targets/esp32s3/build/project_description.json'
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


class CcacheEnvTest(unittest.TestCase):
    def test_windows_uses_only_pinned_ccache_never_strawberry_on_path(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            strawberry = root / 'Strawberry' / 'c' / 'bin'
            strawberry.mkdir(parents=True)
            (strawberry / 'ccache.exe').write_bytes(b'strawberry')
            local = root / 'LocalAppData'
            # Pinned binary absent -> never picks up Strawberry on PATH.
            base_env = {'LOCALAPPDATA': str(local), 'PATH': str(strawberry)}
            self.assertIsNone(validate.find_ccache(base_env, windows=True))
            disabled = validate.ccache_env(base_env, windows=True)
            self.assertEqual(disabled['CCACHE_DISABLE'], '1')
            self.assertNotIn('CMAKE_CXX_COMPILER_LAUNCHER', disabled)
            self.assertEqual(validate.check_ccache_status('host-win', [validate.Step('b', ['cmake'], env=disabled)]), 'off')

            # Install pinned ccache.exe -> picked up exclusively.
            pinned = local / 'drivelink' / 'tools' / f'ccache-{validate.CCACHE_WIN_VERSION}' / 'ccache.exe'
            pinned.parent.mkdir(parents=True)
            pinned.write_bytes(b'pinned')
            self.assertEqual(validate.find_ccache(base_env, windows=True), pinned.as_posix())
            enabled = validate.ccache_env(base_env, basedir=root / 'wt', windows=True)
            self.assertEqual(enabled['CMAKE_C_COMPILER_LAUNCHER'], pinned.as_posix())
            self.assertEqual(enabled['CMAKE_CXX_COMPILER_LAUNCHER'], pinned.as_posix())
            self.assertEqual(enabled['CCACHE_DIR'], str(local / 'drivelink' / 'ccache'))
            self.assertEqual(enabled['CCACHE_BASEDIR'], str(root / 'wt'))
            self.assertEqual(enabled['CCACHE_NOHASHDIR'], '1')
            self.assertEqual(enabled['CCACHE_COMPILERCHECK'], 'content')
            self.assertEqual(enabled['CCACHE_MAXSIZE'], validate.CCACHE_LOCAL_MAXSIZE)
            self.assertEqual(validate.check_ccache_status('host-win', [validate.Step('b', ['cmake'], env=enabled)]), 'on')

    def test_ccache_env_respects_overrides_and_disable_flag(self):
        with tempfile.TemporaryDirectory() as folder:
            local = Path(folder)
            pinned = local / 'drivelink' / 'tools' / f'ccache-{validate.CCACHE_WIN_VERSION}' / 'ccache.exe'
            pinned.parent.mkdir(parents=True)
            pinned.write_bytes(b'pinned')
            env = {'LOCALAPPDATA': str(local), 'CCACHE_MAXSIZE': '750M', 'CCACHE_DIR': str(local / 'ci-cache')}
            enabled = validate.ccache_env(env, windows=True)
            self.assertEqual(enabled['CCACHE_MAXSIZE'], '750M')
            self.assertEqual(enabled['CCACHE_DIR'], str(local / 'ci-cache'))
            disabled = validate.ccache_env({'LOCALAPPDATA': str(local), 'CCACHE_DISABLE': '1'}, windows=True)
            self.assertEqual(disabled['CCACHE_DISABLE'], '1')
            self.assertNotIn('CMAKE_CXX_COMPILER_LAUNCHER', disabled)

    def test_native_linux_plan_host_and_agent_pass_fetchcontent_cache_when_set(self):
        steps = validate.plan_host('linux', 'linux', '4', env={'DRIVELINK_DEPS_CACHE': '/cache/deps'})
        self.assertIn('-DFETCHCONTENT_BASE_DIR=/cache/deps', steps[0].argv)
        steps_no_deps = validate.plan_host('linux', 'linux', '4', env={})
        self.assertFalse(any(arg.startswith('-DFETCHCONTENT_BASE_DIR=') for arg in steps_no_deps[0].argv))

        with mock.patch.object(validate, 'WINDOWS', False), \
                mock.patch.object(validate, 'linux_probe', return_value=None), \
                mock.patch.object(validate, 'find_ccache', return_value='/usr/bin/ccache'), \
                mock.patch.dict(validate.os.environ, {'HOME': '/home/u', 'DRIVELINK_DEPS_CACHE': '/cache/deps'}, clear=True):
            agent_steps = validate.plan_agent('4')
        self.assertIn('-DFETCHCONTENT_BASE_DIR=/cache/deps', agent_steps[0].argv)
        self.assertEqual(agent_steps[0].env['CMAKE_CXX_COMPILER_LAUNCHER'], '/usr/bin/ccache')

        with mock.patch.object(validate, 'WINDOWS', False), \
                mock.patch.object(validate, 'linux_probe', return_value=None), \
                mock.patch.object(validate, 'find_ccache', return_value=None), \
                mock.patch.dict(validate.os.environ, {}, clear=True):
            agent_plain = validate.plan_agent('4')
        self.assertFalse(any(arg.startswith('-DFETCHCONTENT_BASE_DIR=') for arg in agent_plain[0].argv))
        self.assertEqual(validate.check_ccache_status('agent', agent_plain), 'off')

    def test_plan_host_normalizes_windows_deps_cache_to_posix(self):
        with mock.patch.object(validate, 'WINDOWS', True):
            steps = validate.plan_host('windows-mingw', 'windows-mingw', '4',
                                       env={'DRIVELINK_DEPS_CACHE': r'D:\a\_temp\drivelink-deps'})
        self.assertIn('-DFETCHCONTENT_BASE_DIR=D:/a/_temp/drivelink-deps', steps[0].argv)

    def test_deps_cache_key_rotates_and_cli_prints_without_writing_report(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            cmake_dir = root / 'host' / 'cmake'
            cmake_dir.mkdir(parents=True)
            deps = cmake_dir / 'Dependencies.cmake'
            json_cmake = cmake_dir / 'Json.cmake'
            yaml_cmake = cmake_dir / 'Yaml.cmake'
            deps.write_text('asio v1', encoding='utf-8')
            json_cmake.write_text('json v1', encoding='utf-8')
            yaml_cmake.write_text('rapidyaml v1', encoding='utf-8')
            with mock.patch.object(validate, 'ROOT', root):
                k1 = validate.deps_cache_key()
                self.assertRegex(k1, r'^[0-9a-f]{12}$')
                deps.write_text('asio v2', encoding='utf-8')
                k2 = validate.deps_cache_key()
                self.assertNotEqual(k1, k2)
                json_cmake.write_text('json v2', encoding='utf-8')
                k3 = validate.deps_cache_key()
                self.assertNotEqual(k2, k3)
                yaml_cmake.write_text('rapidyaml v2', encoding='utf-8')
                k4 = validate.deps_cache_key()
                self.assertNotEqual(k3, k4)

            out_dir = root / 'out'
            stdout = ReportTest.Output()
            with mock.patch.object(validate, 'ROOT', root), \
                    mock.patch.object(validate, 'OUT', out_dir), \
                    mock.patch('sys.stdout', stdout):
                code = validate.main(['--deps-key'])
            self.assertEqual(code, 0)
            self.assertEqual(stdout.getvalue().strip(), k4)
            self.assertFalse((out_dir / 'summary.json').exists())

    def test_installer_and_deb_plans_propagate_ccache_env(self):
        with mock.patch.object(validate, 'plan_host_win'), \
                mock.patch.object(validate.shutil, 'which', return_value='C:/ISCC.exe'), \
                mock.patch.object(validate, 'find_ccache', return_value='C:/tools/ccache.exe'), \
                mock.patch.dict(validate.os.environ, {'LOCALAPPDATA': 'C:/Users/u/AppData/Local', 'PATH': ''}, clear=True):
            inst_steps = validate.plan_installer('4')
        self.assertEqual(inst_steps[0].env['CMAKE_CXX_COMPILER_LAUNCHER'], 'C:/tools/ccache.exe')

        with mock.patch.object(validate, 'WINDOWS', False), \
                mock.patch.object(validate, 'linux_probe', return_value=None), \
                mock.patch.object(validate, 'find_ccache', return_value='/usr/bin/ccache'), \
                mock.patch.dict(validate.os.environ, {'HOME': '/home/u', 'PATH': '/usr/bin'}, clear=True):
            with mock.patch.dict(sys.modules, {'package_linux': mock.Mock(
                    os_release=mock.Mock(return_value=('ubuntu', '26.04')),
                    gui_supported=mock.Mock(return_value=True))}):
                deb_steps = validate.plan_deb('4')
        self.assertEqual(deb_steps[0].env['CMAKE_CXX_COMPILER_LAUNCHER'], '/usr/bin/ccache')

    def test_wsl_plans_use_per_worktree_src_symlink_and_basedir(self):
        probe = (['wsl.exe'], {'WSL_UTF8': '1'}, '/home/user', '/home/user/.cache/drivelink/wt-1234', '/usr/bin/ccache')
        with mock.patch.object(validate, 'WINDOWS', True), \
                mock.patch.object(validate, 'linux_probe', return_value=probe), \
                mock.patch.dict(sys.modules, {'version': mock.Mock(full=mock.Mock(return_value='0.3.2'))}):
            host_steps = validate.plan_host_linux('4')
            agent_steps = validate.plan_agent('4')
            deb_steps = validate.plan_deb('4')
            ros_steps = validate.plan_ros('4')
        for steps in (host_steps, agent_steps, deb_steps, ros_steps):
            self.assertEqual(steps[0].env['CCACHE_BASEDIR'], '/home/user/.cache/drivelink/wt-1234')
            self.assertIn('CCACHE_BASEDIR', steps[0].env['WSLENV'].split(':'))
        self.assertIn('/home/user/.cache/drivelink/wt-1234/src/host/superbuild', host_steps[0].argv)
        self.assertIn('/home/user/.cache/drivelink/wt-1234/src/host/superbuild', agent_steps[0].argv)
        self.assertEqual(deb_steps[0].env['DRIVELINK_SOURCE_DIR'], '/home/user/.cache/drivelink/wt-1234/src')
        self.assertIn('/home/user/.cache/drivelink/wt-1234/src', ros_steps[0].argv)

    def test_superbuild_cmakelists_guards_ccache_auto_find_with_not_win32(self):
        cmake = (validate.ROOT / 'host' / 'superbuild' / 'CMakeLists.txt').read_text(encoding='utf-8')
        line = next(l for l in cmake.splitlines() if 'CMAKE_CXX_COMPILER_LAUNCHER' in l)
        self.assertIn('NOT WIN32', line)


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

    def test_run_check_records_step_timings_in_order(self):
        steps = [
            validate.Step('first', [sys.executable, '-c', "print('one')"], cwd=self.out),
            validate.Step('second', [sys.executable, '-c', "print('two')"], cwd=self.out, kind='build'),
        ]
        timings = []
        self.assertFalse(validate.run_check(self.check, steps, {}, verbose=False, timings=timings))
        self.assertEqual([item['title'] for item in timings], ['first', 'second'])
        self.assertEqual([item['kind'] for item in timings], ['test', 'build'])
        for item in timings:
            self.assertLessEqual(item['started_at'], item['finished_at'])
            self.assertGreaterEqual(item['duration_seconds'], 0)

    def test_run_check_records_timings_up_to_failing_step(self):
        steps = [
            validate.Step('first', [sys.executable, '-c', "print('one')"], cwd=self.out),
            validate.Step('boom', [sys.executable, '-c', "import sys; sys.exit(2)"], cwd=self.out),
            validate.Step('after', [sys.executable, '-c', "print('never')"], cwd=self.out),
        ]
        timings = []
        with self.assertRaises(validate.Failed):
            validate.run_check(self.check, steps, {}, verbose=False, timings=timings)
        self.assertEqual([item['title'] for item in timings], ['first', 'boom'])
        for item in timings:
            self.assertEqual(item['kind'], 'test')
            self.assertLessEqual(item['started_at'], item['finished_at'])
            self.assertGreaterEqual(item['duration_seconds'], 0)

    def test_run_check_records_single_entry_on_compiler_crash_retry(self):
        step = validate.Step('compile', [sys.executable, '-c', self.CRASH.format(always=False)],
                             cwd=self.out, warning_free=True, kind='build')
        timings = []
        self.assertTrue(validate.run_check(self.check, [step], {}, verbose=False, timings=timings))
        self.assertEqual(len(timings), 1)
        self.assertEqual(timings[0]['title'], 'compile')
        self.assertEqual(timings[0]['kind'], 'build')
        self.assertGreaterEqual(timings[0]['duration_seconds'], 0)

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
        self.shared_passes = self.out / 'shared' / 'passes.json'
        self.source = {'revision': 'a' * 40, 'dirty': False, 'worktree': str(self.out / 'wt')}
        self.checks = [validate.Check(name, '', mock.Mock(return_value=[
            validate.Step('step-a', ['x']),
            validate.Step('step-b', ['y']),
        ])) for name in ('gen', 'native')]
        patches = {
            'OUT': self.out, 'WINDOWS': False, 'GROUPS': False, 'CI': False,
            'CHECKS': self.checks, 'revision': mock.Mock(return_value='aaaaaaa'),
            'source_snapshot': mock.Mock(side_effect=lambda: dict(self.source)),
            'shared_passes_path': mock.Mock(return_value=self.shared_passes),
            'fingerprint': mock.Mock(return_value='input-hash'),
            'run_check': mock.Mock(side_effect=self.execute),
        }
        for name, value in patches.items():
            patch = mock.patch.object(validate, name, value)
            patch.start()
            self.addCleanup(patch.stop)

    def execute(self, check, steps, previous, verbose, timings=None):
        (self.out / f'{check.name}.log').write_text('check output')
        if timings is not None:
            for step in steps:
                timings.append({'title': step.title, 'kind': step.kind, 'duration_seconds': 0.1})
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
        self.assertEqual(report['concurrency'], 'builds')
        self.assertEqual(report['request']['concurrency'], 'builds')
        self.assertEqual(report['request']['max_builds'], validate.DEFAULT_MAX_BUILDS)
        self.assertEqual(report['source'], self.source)
        self.assertEqual(report['status'], 'passed')
        self.assertTrue(report['full_gate_passed'])
        self.assertEqual(report['omitted_checks'], [])
        self.assertEqual(report['hardware_status'], 'not_run')
        self.assertLessEqual(report['started_at'], report['finished_at'])
        state = json.loads((self.out / 'state.json').read_text())
        shared = json.loads(self.shared_passes.read_text())['passes']
        for record in report['checks']:
            self.assertEqual(record['status'], 'passed')
            self.assertEqual(record['concurrency'], 'builds')
            self.assertEqual(record['input_fingerprint'], 'input-hash')
            self.assertGreaterEqual(record['duration_seconds'], 0)
            self.assertTrue(Path(record['log_path']).is_absolute())
            self.assertTrue(Path(record['log_path']).is_file())
            self.assertEqual(record['execution']['source'], self.source)
            self.assertEqual(shared[record['name']]['input-hash']['execution'], record['execution'])
            self.assertEqual(state[record['name']], {'warned': False, 'build_dir': None})
            self.assertFalse(record['compiler_crash_retried'])
            self.assertEqual(record['steps'], [
                {'title': 'step-a', 'kind': 'test', 'duration_seconds': 0.1},
                {'title': 'step-b', 'kind': 'test', 'duration_seconds': 0.1},
            ])
        self.assertIsNone(report['checks'][0]['ccache'])
        self.assertEqual(report['checks'][1]['ccache'], 'off')
        self.assertIn('native      pass (ccache: off)', self.output)
        self.assertIn('Result: PASS', self.output)
        summary_output = ''.join(line for line in self.output.splitlines(keepends=True)
                                 if not line.rstrip().endswith('running...'))
        self.assertEqual((self.out / 'summary.txt').read_text(), summary_output)

    def test_report_records_ccache_on_when_launcher_is_configured(self):
        self.checks[1].plan.return_value = [
            validate.Step('configure', ['cmake'], env={'CMAKE_CXX_COMPILER_LAUNCHER': '/usr/bin/ccache'}),
        ]
        code, report = self.run_main()
        self.assertEqual(code, 0)
        self.assertIsNone(report['checks'][0]['ccache'])
        self.assertEqual(report['checks'][1]['ccache'], 'on')
        self.assertNotIn('(ccache: off)', self.output)

    def test_reuse_keeps_original_provenance_separate_from_current_revision(self):
        _, original = self.run_main()
        self.source = {'revision': 'b' * 40, 'dirty': True, 'worktree': str(self.out / 'wt')}
        validate.run_check.reset_mock()
        _, reused = self.run_main()
        self.assertEqual(reused['source'], self.source)
        self.assertTrue(reused['full_gate_passed'])
        validate.run_check.assert_not_called()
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
        code, report = self.run_main('--only', 'gen')
        self.assertEqual(code, 0)
        self.assertFalse(report['full_gate_passed'])
        self.assertEqual(report['omitted_checks'], ['native'])
        record = report['checks'][0]
        self.assertEqual(record['status'], 'reused')
        self.assertIsNone(record['execution'])
        self.assertIsNone(record['steps'])
        self.assertIsNone(record['log_path'])
        self.assertIsNone(report['checks'][1]['steps'])
        self.assertEqual(report['checks'][1]['status'], 'not_selected')
        validate.run_check.assert_not_called()

    def test_fail_fast_distinguishes_failure_from_unexecuted_checks(self):
        def fail(check, steps, previous, verbose, timings=None):
            (self.out / f'{check.name}.log').write_text('boom')
            if timings is not None:
                timings.append({'title': steps[0].title, 'kind': steps[0].kind, 'duration_seconds': 0.25})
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
        self.assertEqual(failure['steps'], [{'title': 'step-a', 'kind': 'test', 'duration_seconds': 0.25}])
        self.assertIsNotNone(failure['execution'])
        self.assertTrue(Path(failure['log_path']).is_file())
        self.assertEqual(skipped['status'], 'skipped_after_failure')
        self.assertIsNone(skipped['steps'])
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
        self.assertIsNone(record['steps'])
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

    def test_real_run_check_captures_step_timings_in_summary_json(self):
        self.checks[0].plan.return_value = [
            validate.Step('alpha', [sys.executable, '-c', "print('a')"], cwd=self.out),
            validate.Step('beta', [sys.executable, '-c', "print('b')"], cwd=self.out),
        ]
        with mock.patch.object(validate, 'run_check', REAL_RUN_CHECK):
            code, report = self.run_main('--only', 'gen')
        self.assertEqual(code, 0)
        steps = report['checks'][0]['steps']
        self.assertEqual([item['title'] for item in steps], ['alpha', 'beta'])
        self.assertEqual([item['kind'] for item in steps], ['test', 'test'])
        for item in steps:
            self.assertLessEqual(item['started_at'], item['finished_at'])
            self.assertGreaterEqual(item['duration_seconds'], 0)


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

    def run_in_worktree(self, root, *args, check_fn=None, checks=None):
        out = root / 'build' / 'validate'
        if checks is None:
            checks = [validate.Check('gen', '', mock.Mock(return_value=[validate.Step('s1', ['x'])]),
                                     build_dir=root / 'build/demo')]

        def default_run(check, steps, previous, verbose, timings=None):
            (out / f'{check.name}.log').write_text(f'ok from {root.name}', encoding='utf-8')
            if timings is not None:
                timings.append({'title': 's1', 'duration_seconds': 0.1})
            return False

        stdout = ReportTest.Output()
        runner = check_fn or default_run
        with mock.patch.object(validate, 'ROOT', root), \
                mock.patch.object(validate, 'OUT', out), \
                mock.patch.object(validate, 'CI', False), \
                mock.patch.object(validate, 'WINDOWS', False), \
                mock.patch.object(validate, 'GROUPS', False), \
                mock.patch.object(validate, 'CHECKS', checks), \
                mock.patch.object(validate, 'run_check', side_effect=runner) as run_mock, \
                mock.patch('sys.stdout', stdout):
            code = validate.main(list(args) or ['--only', 'gen'])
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
            raise validate.Failed('warned', 'x: warning: bad', warned=True)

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
        with mock.patch.object(validate.os, 'replace', side_effect=OSError('disk full')):
            with self.assertRaises(OSError):
                validate.record_shared_pass('gen', 'new-fp', {'execution': {}}, path=passes_file)
        self.assertEqual(passes_file.read_bytes(), previous)
        self.assertEqual(list(passes_file.parent.glob('passes-*.tmp')), [])

    def test_concurrent_shared_pass_writes_keep_all_entries(self):
        passes_file = (self.wt1 / '.git' / 'drivelink-validate' / 'passes.json').resolve()
        errors = []

        def worker(idx):
            try:
                validate.record_shared_pass('gen', f'fp-{idx}', {'idx': idx}, path=passes_file)
            except BaseException as exc:  # pragma: no cover
                errors.append(exc)

        threads = [threading.Thread(target=worker, args=(i,)) for i in range(12)]
        for thread in threads:
            thread.start()
        for thread in threads:
            thread.join()

        self.assertEqual(errors, [])
        loaded = validate.load_shared_passes(passes_file)
        self.assertEqual(set(loaded['gen']), {f'fp-{i}' for i in range(12)})

    def test_ci_disables_shared_passes_path(self):
        with mock.patch.object(validate, 'CI', True):
            self.assertIsNone(validate.shared_passes_path())

    def test_prunes_oldest_fingerprints_per_check(self):
        passes_file = (self.wt1 / '.git' / 'drivelink-validate' / 'passes.json').resolve()
        with mock.patch.object(validate, 'SHARED_PASSES_MAX_PER_CHECK', 3):
            for i in range(5):
                validate.record_shared_pass('gen', f'fp-{i}', {'idx': i}, path=passes_file)
        loaded = validate.load_shared_passes(passes_file)
        self.assertEqual(list(loaded['gen']), ['fp-2', 'fp-3', 'fp-4'])

    def test_reused_upstream_producer_from_other_worktree_reruns_before_consumer_and_stale_artifacts_not_shared(self):
        deb_calls = []
        apt_calls = []

        def make_checks(root):
            def plan_deb(_jobs):
                return [validate.Step('pkg', ['x'], cwd=root, kind='build')]

            def plan_apt(_jobs):
                return [validate.Step('repo', ['x'], cwd=root, kind='build')]

            return [
                validate.Check('deb', '', plan_deb, inputs=('host',),
                               artifacts_dir='build/deb', artifacts_glob='*.deb'),
                validate.Check('apt-repo', '', plan_apt, inputs=('host', 'packaging/apt'),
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
                        raise validate.Failed('missing build/deb/pkg.deb')
                return False

            return run_fn

        # wt1 builds deb and passes apt-repo.
        c1, r1, _, _ = self.run_in_worktree(
            self.wt1, '--only', 'deb', 'apt-repo',
            checks=make_checks(self.wt1), check_fn=runner_for(self.wt1),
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
            checks=make_checks(self.wt2), check_fn=runner_for(self.wt2),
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
            checks=make_checks(self.wt2), check_fn=runner_for(self.wt2),
        )
        self.assertEqual(c3, 0)
        passes_file = (self.wt1 / '.git' / 'drivelink-validate' / 'passes.json').resolve()
        apt_bucket = validate.load_shared_passes(passes_file).get('apt-repo', {})
        with mock.patch.object(validate, 'ROOT', self.wt2), mock.patch.object(validate, 'CI', False):
            v3_fp = validate.fingerprint(make_checks(self.wt2)[1])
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
                    mock.patch.object(validate, 'record_shared_pass', side_effect=PermissionError('antivirus lock')):
                code, rep, out, _ = self.run_in_worktree(
                    self.wt1, '--only', 'gen', '--force', '--concurrency', mode,
                )
            self.assertEqual(code, 0)
            self.assertEqual(rep['checks'][0]['status'], 'passed')
            self.assertIn('warning: could not record shared pass', out)

    def test_passes_lock_protects_concurrent_multiprocess_writes(self):
        passes_file = (self.wt1 / '.git' / 'drivelink-validate' / 'passes.json').resolve()
        tools_dir = str(Path(validate.__file__).resolve().parent)
        worker_code = (
            'import pathlib, sys; '
            f'sys.path.insert(0, {tools_dir!r}); '
            'import validate; '
            'p = pathlib.Path(sys.argv[1]); '
            'idx = int(sys.argv[2]); '
            "validate.record_shared_pass('gen', f'proc-fp-{idx}', {'idx': idx}, path=p)"
        )
        procs = [
            subprocess.Popen([sys.executable, '-c', worker_code, str(passes_file), str(i)],
                             stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
            for i in range(6)
        ]
        for proc in procs:
            out, err = proc.communicate(timeout=30)
            self.assertEqual(proc.returncode, 0, (out, err))
        loaded = validate.load_shared_passes(passes_file)
        self.assertEqual(set(loaded['gen']), {f'proc-fp-{i}' for i in range(6)})


class GitHubSummaryTest(unittest.TestCase):
    def test_format_duration_handles_none_seconds_minutes_and_rounding(self):
        self.assertEqual(validate.format_duration(None), '-')
        self.assertEqual(validate.format_duration(0.0), '0.0 s')
        self.assertEqual(validate.format_duration(12.34), '12.3 s')
        self.assertEqual(validate.format_duration(59.94), '59.9 s')
        self.assertEqual(validate.format_duration(60.0), '60.0 s (1m 00s)')
        self.assertEqual(validate.format_duration(119.99), '120.0 s (2m 00s)')

    def test_format_github_summary_renders_checks_steps_retries_failures_and_escapes(self):
        report = {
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
        markdown = validate.format_github_summary(report)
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
        report = {
            'status': 'passed',
            'request': {'mode': 'quick', 'only': None},
            'checks': [{'name': 'gen', 'status': 'passed', 'duration_seconds': 1.0,
                        'compiler_crash_retried': False, 'steps': []}],
        }
        with tempfile.TemporaryDirectory() as folder:
            summary_file = Path(folder) / 'step-summary.md'
            summary_file.write_text('existing\n', encoding='utf-8')
            validate.write_github_summary(report, path=summary_file)
            text = summary_file.read_text(encoding='utf-8')
            self.assertTrue(text.startswith('existing\n### Validation timings (`quick`) — PASS'))
        with mock.patch.dict(os.environ, {}, clear=True):
            validate.write_github_summary(report)

    def test_main_writes_step_summary_only_under_github_actions(self):
        with tempfile.TemporaryDirectory() as folder:
            out = Path(folder) / 'out'
            summary_file = Path(folder) / 'summary.md'
            checks = [validate.Check('gen', '', mock.Mock(return_value=[validate.Step('s1', ['x'])]))]

            def fake_run_check(check, steps, previous, verbose, timings=None):
                (out / f'{check.name}.log').write_text('ok', encoding='utf-8')
                if timings is not None:
                    timings.append({'title': steps[0].title, 'duration_seconds': 0.5})
                return False

            with mock.patch.object(validate, 'OUT', out), \
                    mock.patch.object(validate, 'WINDOWS', False), \
                    mock.patch.object(validate, 'CHECKS', checks), \
                    mock.patch.object(validate, 'revision', return_value='aaaaaaa'), \
                    mock.patch.object(validate, 'source_snapshot', return_value={'revision': 'a' * 40, 'dirty': False}), \
                    mock.patch.object(validate, 'shared_passes_path', return_value=None), \
                    mock.patch.object(validate, 'fingerprint', return_value=None), \
                    mock.patch.object(validate, 'run_check', side_effect=fake_run_check), \
                    mock.patch.object(sys, 'stdout', ReportTest.Output()), \
                    mock.patch.dict(os.environ, {'GITHUB_STEP_SUMMARY': str(summary_file)}):
                with mock.patch.object(validate, 'GROUPS', False):
                    self.assertEqual(validate.main(['--only', 'gen']), 0)
                self.assertFalse(summary_file.exists())

                with mock.patch.object(validate, 'GROUPS', True):
                    self.assertEqual(validate.main(['--only', 'gen']), 0)
                text = summary_file.read_text(encoding='utf-8')
                self.assertIn('### Validation timings (`gen`) — PASS', text)
                self.assertIn('| | s1 |  | 0.5 s |', text)


class AffectedTest(unittest.TestCase):
    """--affected: the real CHECKS, CI_JOBS, and CI_MATRICES against a scratch repo."""
    AUX_MOTOR_FILES = ('firmware/components/cascade/src/cascade.cpp',
                       'firmware/components/pid/include/pid_kernel.hpp',
                       'firmware/components/velocity_estimator/src/velocity_estimator.cpp')
    FILES = ('firmware/targets/esp32s3/main/app.cpp', 'firmware/components/core/core.cpp', 'protocol/frame.h',
             'firmware/targets/esp32s3/notices/notices.json', 'firmware/targets/esp32s3/partitions.csv',
             'firmware/test/uart_comm/main/test_uart_comm_main.cpp',
             'protocol/defs/core.yaml', 'host/gui/main.cpp', 'host/ros/node.cpp', 'docs/development.md',
             'guide/index.md', 'plans/status.md', '.claude/skill.md', '.github/workflows/ci.yml',
             'tools/validate.py', 'tools/setup_linux.sh', 'tools/setup_windows.py',
             'tools/apt_repo.py', 'tools/package_fw.py', 'tools/ci.Dockerfile', 'tools/ros.Dockerfile',
             'README.md', 'host/test/installed_packages_smoke.py',
             'aux_controller/common/src/channel_bank.cpp', 'aux_controller/test/native/test_x.cpp',
             'aux_controller/test/support/src/fake_bus.cpp', 'aux_controller/targets/esp32s3/main/app_main.cpp',
             'firmware/platforms/esp_idf/motor_hal/src/esp_motor.cpp', 'firmware/components/core/src/core.cpp',
             'firmware/components/core_os/include/core_os/clock.hpp', 'hwcaps/src/checker.cpp',
             'hwcaps/defs/boards/esp32s3_devkit.yaml', *AUX_MOTOR_FILES)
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

    def run_cli(self, *args):
        out, err = ReportTest.Output(), io.StringIO()
        with mock.patch('sys.stdout', out), mock.patch('sys.stderr', err):
            code = validate.main(['--affected', *args])
        self.assertEqual(code, 0)
        return json.loads(out.getvalue()), err.getvalue()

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
        checks, jobs, _ = self.change('firmware/targets/esp32s3/main/app.cpp')
        self.assertEqual(checks, ['gen', 'fw-s3', 'fw-nolog', 'fw-s3-package'])
        self.assertEqual(self.running(jobs), {'native-tests', 'firmware', 'firmware-package'})

    def test_s3_partition_table_also_selects_hil_unit(self):
        checks, _, _ = self.change('firmware/targets/esp32s3/partitions.csv')
        self.assertEqual(checks, ['gen', 'hil-unit', 'fw-s3', 'fw-nolog', 'fw-s3-package'])

    def test_s3_notices_select_the_package_but_not_the_app(self):
        checks, _, _ = self.change('firmware/targets/esp32s3/notices/notices.json')
        self.assertEqual(checks, ['gen', 'fw-s3-package'])

    def test_uart_hil_app_selects_its_build(self):
        checks, _, _ = self.change('firmware/test/uart_comm/main/test_uart_comm_main.cpp')
        self.assertEqual(checks, ['gen', 'hil-unit', 'fw-s3-hil-app'])

    def test_firmware_components_reach_native_host_and_firmware(self):
        checks, _, _ = self.change('firmware/components/core/core.cpp')
        for name in ('native', 'host-win', 'host-linux', 'agent', 'fw-s3', 'fw-nolog', 'fw-s3-hil-app', 'fw-s3-package'):
            self.assertIn(name, checks)
        self.assertNotIn('guide', checks)
        self.assertNotIn('ros-deb', checks)

    def test_aux_native_tests_select_only_aux_native(self):
        checks, jobs, _ = self.change('aux_controller/test/native/test_x.cpp')
        self.assertEqual(checks, ['gen', 'aux-native'])
        self.assertEqual(self.running(jobs), {'native-tests'})

    def test_hwcaps_changes_reach_everything_that_links_it(self):
        # Core checks pins on the hwcaps board, libdrivelink links it and the
        # ROS packages ship it; the aux native tests build it strictly.
        checks, _, _ = self.change('hwcaps/src/checker.cpp')
        for name in ('native', 'aux-native', 'host-win', 'host-linux', 'agent', 'deb', 'ros', 'ros-deb',
                     'ros-deb-install', 'fw-s3', 'fw-nolog'):
            self.assertIn(name, checks)
        self.assertNotIn('guide', checks)
        self.assertNotIn('fw-s3-hil-app', checks)
        self.assertNotIn('aux-s3', checks)

    def test_board_files_select_the_bench_inventory_tests(self):
        # hil-unit checks the bench inventory against the S3 board's pin table.
        checks, _, _ = self.change('hwcaps/defs/boards/esp32s3_devkit.yaml')
        self.assertIn('hil-unit', checks)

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
        checks, _, _ = self.change('firmware/platforms/esp_idf/motor_hal/src/esp_motor.cpp')
        self.assertIn('aux-s3', checks)
        self.assertIn('fw-s3', checks)

    def test_motor_control_dependencies_select_both_aux_checks(self):
        for path in self.AUX_MOTOR_FILES:
            with self.subTest(path=path):
                self.git('switch', '--detach', 'base')
                checks, jobs, _ = self.change(path)
                self.assertIn('aux-native', checks)
                self.assertIn('aux-s3', checks)
                self.assertTrue(jobs['native-tests'])
                self.assertTrue(jobs['aux-s3'])

    def test_clock_header_selects_the_aux_s3_build(self):
        checks, jobs, _ = self.change('firmware/components/core_os/include/core_os/clock.hpp')
        self.assertIn('aux-s3', checks)
        self.assertNotIn('aux-native', checks)
        self.assertTrue(jobs['aux-s3'])

    def test_other_firmware_components_skip_the_aux_s3_build(self):
        checks, _, _ = self.change('firmware/components/core/src/core.cpp')
        self.assertNotIn('aux-s3', checks)

    def test_aux_common_also_selects_the_checks_that_build_vdev(self):
        # vdev's bus.sim builds the aux common code (aux controller Phase 5b),
        # and the S3 aux target builds it too.
        checks, jobs, _ = self.change('aux_controller/common/src/channel_bank.cpp')
        self.assertEqual(checks, ['gen', 'native', 'aux-native', 'host-win', 'installer', 'host-linux', 'agent',
                                  'deb', 'apt-repo', 'ros', 'ros-jazzy', 'ros-deb-install', 'aux-s3'])
        self.assertNotIn('fw-s3', checks)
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
        self.assertFalse(jobs['firmware-package'])
        self.assertTrue(jobs['linux-install'])

    def test_ros_selects_the_ros_checks(self):
        checks, _, _ = self.change('host/ros/node.cpp')
        self.assertEqual(checks, ['gen', 'ros', 'ros-jazzy', 'ros-deb', 'ros-deb-install'])

    def test_the_workflow_or_validate_py_or_ci_dockerfile_select_everything(self):
        for name in ('.github/workflows/ci.yml', 'tools/validate.py', 'tools/ci.Dockerfile'):
            with self.subTest(name):
                checks, jobs, reason = self.change(name)
                self.assertEqual(checks, self.EVERYTHING)
                self.assertIn('every check', reason)
                self.assertTrue(all(jobs.values()))
                result, _ = self.run_cli('base')
                self.assertEqual(result['arches'], ['amd64'])
                result_full, _ = self.run_cli('base', '--full')
                self.assertEqual(result_full['arches'], ['amd64', 'arm64'])
                self.git('reset', '-q', '--hard', 'base')

    def test_setup_linux_and_ros_dockerfile_select_their_jobs(self):
        checks, jobs, _ = self.change('tools/setup_linux.sh')
        self.assertIn('native', checks)
        self.assertIn('aux-native', checks)
        self.assertIn('host-linux', checks)
        self.assertIn('ros', checks)
        for job in ('native-tests', 'host-linux-tests', 'agent', 'linux-package',
                    'linux-install', 'apt-repo', 'ros', 'ros-deb', 'apt-install',
                    'guide-preview', 'firmware-package'):
            self.assertTrue(jobs[job], job)
        for job in ('host-windows-tests', 'host-windows-package', 'firmware'):
            self.assertFalse(jobs[job], job)

        self.git('reset', '-q', '--hard', 'base')
        checks, jobs, _ = self.change('tools/ros.Dockerfile')
        self.assertEqual(checks, ['gen', 'ros', 'ros-jazzy', 'ros-deb', 'ros-deb-install'])
        self.assertTrue(jobs['ros'])
        self.assertTrue(jobs['ros-deb'])
        self.assertTrue(jobs['apt-install'])
        self.assertFalse(jobs['host-linux-tests'])
        self.assertFalse(jobs['agent'])
        self.assertFalse(jobs['firmware'])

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

    def test_setup_windows_selects_windows_jobs(self):
        checks, jobs, _ = self.change('tools/setup_windows.py')
        self.assertEqual(checks, ['gen', 'host-win', 'installer'])
        self.assertTrue(jobs['host-windows-tests'])
        self.assertTrue(jobs['host-windows-package'])

    def test_apt_repo_and_package_fw_select_guide_preview(self):
        checks, jobs, _ = self.change('tools/apt_repo.py')
        self.assertIn('apt-repo', checks)
        self.assertTrue(jobs['guide-preview'])

        self.git('reset', '-q', '--hard', 'base')
        checks, jobs, _ = self.change('tools/package_fw.py')
        self.assertIn('fw-s3-package', checks)
        self.assertTrue(jobs['firmware-package'])
        self.assertTrue(jobs['guide-preview'])

    def test_only_commits_count(self):
        (self.root / 'firmware/targets/esp32s3/main/app.cpp').write_text('uncommitted')
        self.assertEqual(validate.affected('base')[0], [])

    def test_changes_on_the_base_after_the_fork_do_not_count(self):
        self.git('checkout', '-q', '-b', 'topic')
        self.change('docs/development.md')
        self.git('checkout', '-q', '-B', 'main', 'base')
        self.change('firmware/targets/esp32s3/main/app.cpp')
        self.git('checkout', '-q', 'topic')
        self.assertEqual(validate.affected('main')[0], ['gen'])

    def test_no_revision_or_a_git_error_selects_everything(self):
        self.assertEqual(validate.affected(None)[0], self.EVERYTHING)
        checks, _, reason = validate.affected('no-such-revision')
        self.assertEqual(checks, self.EVERYTHING)
        self.assertIn('git diff failed', reason)

        for args in ((), ('no-such-revision',)):
            with self.subTest(args=args), mock.patch.object(validate, 'GROUPS', True):
                result, err = self.run_cli(*args)
                self.assertEqual(result['checks'], self.EVERYTHING)
                self.assertTrue(all(result['jobs'].values()))
                self.assertEqual(result['arches'], ['amd64', 'arm64'])
                for job in validate.CI_MATRICES:
                    self.assertEqual(len(result['matrices'][job]['include']), 4)
                if args:
                    self.assertIn('::warning::validate.py --affected: git diff failed', err)

    def test_the_cli_prints_one_json_line_and_filters_pr_matrices_to_amd64(self):
        self.change('firmware/targets/esp32s3/main/app.cpp')
        result, err = self.run_cli('base')
        self.assertEqual(result['checks'], ['gen', 'fw-s3', 'fw-nolog', 'fw-s3-package'])
        self.assertTrue(result['jobs']['firmware'])
        self.assertTrue(result['jobs']['firmware-package'])
        self.assertFalse(result['jobs']['agent'])
        self.assertEqual(result['arches'], ['amd64'])
        for job in validate.CI_MATRICES:
            cells = result['matrices'][job]['include']
            self.assertEqual(len(cells), 2)
            self.assertTrue(all(cell['arch'] == 'amd64' for cell in cells))
        self.assertIn('Affected checks', err)
        self.assertIn('CI architectures: amd64', err)

    def test_full_selects_every_check_and_job_on_every_arch(self):
        self.change('firmware/targets/esp32s3/main/app.cpp')
        result, err = self.run_cli('base', '--full')
        self.assertEqual(result['checks'], self.EVERYTHING)
        self.assertTrue(all(result['jobs'].values()))
        self.assertEqual(result['arches'], ['amd64', 'arm64'])
        for job in validate.CI_MATRICES:
            cells = result['matrices'][job]['include']
            self.assertEqual(len(cells), 4)
            self.assertEqual({cell['arch'] for cell in cells}, {'amd64', 'arm64'})
        self.assertIn('CI architectures: amd64, arm64', err)
        self.assertIn('ci:full: every check', err)

    def test_full_ignores_an_untouched_branch(self):
        result, _ = self.run_cli('base', '--full')
        self.assertEqual(result['checks'], self.EVERYTHING)
        self.assertTrue(all(result['jobs'].values()))
        plain, _ = self.run_cli('base')
        self.assertFalse(any(plain['jobs'].values()))


class CiJobsTest(unittest.TestCase):
    """CI_JOBS and CI_MATRICES against .github/workflows/ci.yml, so they cannot drift."""
    TAG_ONLY = "startsWith(github.ref, 'refs/tags/v')"
    PROFILED_IMAGE_JOBS = {
        'native-tests', 'apt-repo', 'host-linux-tests', 'agent',
        'linux-package', 'ros', 'ros-deb',
    }

    @classmethod
    def setUpClass(cls):
        try:
            import yaml
        except ImportError:
            raise unittest.SkipTest('PyYAML is missing') from None
        workflow = validate.ROOT / '.github/workflows/ci.yml'
        doc = yaml.safe_load(workflow.read_text(encoding='utf-8'))
        cls.on = doc.get(True) or doc.get('on') or {}
        cls.jobs = doc['jobs']
        cls.filtered = {job: spec for job, spec in cls.jobs.items()
                        if job not in ('changes', 'images-build', 'images')
                        and cls.TAG_ONLY not in str(spec.get('if', ''))}

    @staticmethod
    def needs(spec):
        needs = spec.get('needs', [])
        return [needs] if isinstance(needs, str) else list(needs)

    def validated_checks(self, spec):
        """The checks the job's steps pass to `validate.py --only`, matrix values expanded."""
        matrix = spec.get('strategy', {}).get('matrix', {})
        include = matrix.get('include', []) if isinstance(matrix, dict) else []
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
                needs = set(self.needs(spec))
                self.assertIn('changes', needs)
                if job in self.PROFILED_IMAGE_JOBS:
                    self.assertIn('images', needs)
                    self.assertEqual(needs - {'changes', 'images'}, set(validate.CI_JOBS[job].needs))
                else:
                    self.assertNotIn('images', needs)
                    self.assertEqual(needs - {'changes'}, set(validate.CI_JOBS[job].needs))

    def test_each_job_is_gated_on_its_flag(self):
        descendants = self.PROFILED_IMAGE_JOBS | {'linux-install', 'apt-install', 'guide-preview'}
        for job, spec in self.filtered.items():
            with self.subTest(job):
                flag = f"fromJSON(needs.changes.outputs.run).jobs['{job}']"
                if job in descendants:
                    direct = [n for n in self.needs(spec) if n not in ('changes', 'images')]
                    checks = ''.join(f"needs.{n}.result == 'success' && " for n in direct)
                    self.assertEqual(
                        spec.get('if'),
                        f"always() && !failure() && !cancelled() && needs.changes.result == 'success' && {checks}{flag}",
                    )
                else:
                    self.assertEqual(spec.get('if'), flag)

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
        # Artifact-only inputs come from an upstream job's artifact rather than a direct invocation here.
        artifact_inputs = {('guide-preview', 'tools/package_fw.py')}
        for job, spec in validate.CI_JOBS.items():
            script = '\n'.join(str(step.get('run', '')) for step in self.jobs[job]['steps'])
            for path in spec.inputs:
                with self.subTest(job=job, path=path):
                    if (job, path) not in artifact_inputs:
                        self.assertIn(path, script)
                    self.assertTrue((validate.ROOT / path).is_file())

    def test_every_script_run_by_a_job_or_its_actions_selects_that_job(self):
        import yaml
        script_re = re.compile(r'(?:tools|host|firmware)/[A-Za-z0-9_./-]+\.(?:py|sh)')
        action_steps = {}
        for action_yml in (validate.ROOT / '.github/actions').glob('*/action.yml'):
            doc = yaml.safe_load(action_yml.read_text(encoding='utf-8'))
            action_steps[f'./.github/actions/{action_yml.parent.name}'] = [
                (str(s.get('if', '')), set(script_re.findall(str(s.get('run', '')))))
                for s in doc.get('runs', {}).get('steps', [])
            ]

        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            subprocess.run(['git', 'init', '-q'], cwd=root, check=True, capture_output=True)
            all_scripts = set()
            job_scripts = {}
            for job, spec in self.filtered.items():
                is_win_job = 'windows' in str(spec.get('runs-on', '')).lower()
                scripts = set()
                for step in spec.get('steps', []):
                    scripts.update(script_re.findall(str(step.get('run', ''))))
                    uses = str(step.get('uses', ''))
                    for cond, found in action_steps.get(uses, ()):
                        if "runner.os == 'Windows'" in cond and not is_win_job:
                            continue
                        if "runner.os != 'Windows'" in cond and is_win_job:
                            continue
                        scripts.update(found)
                job_scripts[job] = scripts
                all_scripts.update(scripts)
            for rel in sorted(all_scripts):
                (root / rel).parent.mkdir(parents=True, exist_ok=True)
                (root / rel).write_text('v1', encoding='utf-8')
            subprocess.run(['git', '-c', 'user.name=t', '-c', 'user.email=t@e', 'add', '.'],
                           cwd=root, check=True, capture_output=True)
            subprocess.run(['git', '-c', 'user.name=t', '-c', 'user.email=t@e', 'commit', '-q', '-m', 'base'],
                           cwd=root, check=True, capture_output=True)
            subprocess.run(['git', 'tag', 'base'], cwd=root, check=True, capture_output=True)

            with mock.patch.object(validate, 'ROOT', root):
                for job, scripts in job_scripts.items():
                    for rel in sorted(scripts):
                        with self.subTest(job=job, script=rel):
                            (root / rel).write_text('v2', encoding='utf-8')
                            subprocess.run(['git', '-c', 'user.name=t', '-c', 'user.email=t@e',
                                            'commit', '-q', '-am', 'edit'],
                                           cwd=root, check=True, capture_output=True)
                            checks, own, _ = validate.affected('base')
                            jobs = validate.ci_jobs(checks, own)
                            self.assertTrue(jobs[job], f'changing {rel} did not select {job}')
                            subprocess.run(['git', 'reset', '-q', '--hard', 'base'],
                                           cwd=root, check=True, capture_output=True)

    def test_every_check_but_the_local_only_ones_runs_in_ci(self):
        in_ci = {name for spec in validate.CI_JOBS.values() for name in spec.checks}
        self.assertEqual(in_ci, {check.name for check in validate.CHECKS} - {'ros-jazzy', 'fw-s3'})

    def test_firmware_matrix_drops_fw_and_release_keeps_firmware(self):
        include = self.jobs['firmware']['strategy']['matrix']['include']
        self.assertEqual([entry['check'] for entry in include], ['fw-nolog', 'fw-s3-hil-app'])
        release_needs = self.needs(self.jobs['release'])
        self.assertIn('firmware', release_needs)
        self.assertIn('firmware-package', release_needs)

    def test_matrix_jobs_read_dynamic_matrices_and_apt_repo_reads_arches(self):
        for job in validate.CI_MATRICES:
            with self.subTest(job=job):
                self.assertEqual(self.jobs[job]['strategy']['matrix'],
                                 f"${{{{ fromJSON(needs.changes.outputs.run).matrices['{job}'] }}}}")
        apt_steps = self.jobs['apt-repo']['steps']
        build_step = next(step for step in apt_steps if 'DRIVELINK_APT_DEBS' in step.get('env', {}))
        self.assertEqual(build_step['env']['DRIVELINK_APT_ARCHES'],
                         '${{ join(fromJSON(needs.changes.outputs.run).arches, \',\') }}')

    def test_the_changes_job_and_triggers_cover_every_pr_and_ci_full(self):
        self.assertEqual(self.on['pull_request']['types'], ['opened', 'synchronize', 'reopened', 'labeled'])
        self.assertIn('workflow_dispatch', self.on)
        self.assertIn('schedule', self.on)
        changes = self.jobs['changes']
        self.assertIn("github.event.label.name == 'ci:full'", str(changes.get('if', '')))
        raw_ci = (validate.ROOT / '.github/workflows/ci.yml').read_text(encoding='utf-8')
        self.assertIn("github.event.label.name != 'ci:full'", raw_ci)
        self.assertGreater(changes.get('timeout-minutes', 0), 0)
        self.assertIn('run', changes['outputs'])
        checkout = next(step for step in changes['steps'] if str(step.get('uses', '')).startswith('actions/checkout'))
        self.assertEqual(checkout['with']['fetch-depth'], 0)
        script = '\n'.join(str(step.get('run', '')) for step in changes['steps'])
        env_text = '\n'.join(str(step.get('env', '')) for step in changes['steps'])
        self.assertIn('--affected', script)
        self.assertIn('--full', script)
        self.assertIn('ci:full', env_text)
        self.assertNotIn('aux_controller', script)
        for job, spec in self.jobs.items():
            if self.TAG_ONLY in str(spec.get('if', '')) and job not in ('images-build', 'images'):
                self.assertNotIn('changes', self.needs(spec), job)
        release_needs = self.needs(self.jobs['release'])
        self.assertIn('ros', release_needs)
        self.assertIn("needs.ros.result == 'success'", str(self.jobs['release'].get('if', '')))
        self.assertIn('aux-s3', release_needs)
        self.assertIn("needs.aux-s3.result == 'success'", str(self.jobs['release'].get('if', '')))


class AptRepoPlanTest(unittest.TestCase):
    def test_plan_apt_repo_passes_complete_arches_only_in_ci(self):
        for ci, env_arches, expected_tail in (
            (False, '', ['--public-key-out']),
            (True, '', ['--complete']),
            (True, 'amd64', ['--complete', 'amd64']),
            (True, 'amd64,arm64', ['--complete', 'amd64,arm64']),
        ):
            with self.subTest(ci=ci, env_arches=env_arches), \
                    mock.patch.object(validate, 'CI', ci), \
                    mock.patch.object(validate, 'linux_probe', return_value=None), \
                    mock.patch.object(validate, 'need'), \
                    mock.patch.dict(os.environ, {'DRIVELINK_APT_ARCHES': env_arches} if env_arches else {}, clear=True):
                steps = validate.plan_apt_repo('4')
                build_argv = steps[0].argv
                if not ci:
                    self.assertNotIn('--complete', build_argv)
                else:
                    idx = build_argv.index('--complete')
                    self.assertEqual(build_argv[idx:], expected_tail)


class WorkflowTimeoutsTest(unittest.TestCase):
    @staticmethod
    def parse_ci_workflow():
        text = (validate.ROOT / '.github/workflows/ci.yml').read_text(encoding='utf-8')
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
        'ros', 'linux-package', 'ros-deb', 'firmware', 'aux-s3', 'firmware-package', 'native-tests',
    }
    EXPECTED_DEPS_JOBS = {
        'host-windows-tests', 'host-windows-package', 'host-linux-tests', 'agent',
        'ros', 'linux-package', 'ros-deb',
    }
    PUSH_SAVE_GATE = "github.event_name == 'push' && github.ref == 'refs/heads/main'"

    @staticmethod
    def parse_yaml_subset(text):
        """Parse indentation-based YAML mappings, lists of mappings, and block scalars."""
        root = {}
        stack = [(-1, root, None, None)]
        block = None

        def unquote(val):
            if len(val) >= 2 and val[0] == val[-1] and val[0] in ("'", '"'):
                return val[1:-1]
            return val

        for raw in text.splitlines():
            if block is not None:
                stripped = raw.strip()
                indent = len(raw) - len(raw.lstrip(' '))
                if stripped and indent <= block[0]:
                    block[1][block[2]] = '\n'.join(block[3])
                    block = None
                else:
                    block[3].append(raw)
                    continue

            stripped = raw.strip()
            if not stripped or stripped.startswith('#'):
                continue
            indent = len(raw) - len(raw.lstrip(' '))
            while len(stack) > 1 and stack[-1][0] >= indent:
                stack.pop()
            parent = stack[-1][1]

            if stripped.startswith('- '):
                if isinstance(parent, dict) and not parent and stack[-1][2] is not None:
                    new_list = []
                    stack[-1][2][stack[-1][3]] = new_list
                    stack[-1] = (stack[-1][0], new_list, stack[-1][2], stack[-1][3])
                    parent = new_list
                rest = stripped[2:].strip()
                if rest.startswith('{') or ':' not in rest:
                    if isinstance(parent, list):
                        parent.append(rest)
                    continue
                item = {}
                if isinstance(parent, list):
                    parent.append(item)
                key, _, val = rest.partition(':')
                key, val = key.strip(), val.strip()
                if val in ('|', '|-', '>', '>-'):
                    item[key] = ''
                    block = (indent, item, key, [])
                elif val == '':
                    child = {}
                    item[key] = child
                    stack.append((indent + 1, item, None, None))
                    stack.append((indent + 2, child, item, key))
                else:
                    item[key] = unquote(val)
                    stack.append((indent + 1, item, None, None))
                continue

            if ':' in stripped and isinstance(parent, dict):
                key, _, val = stripped.partition(':')
                key, val = key.strip(), val.strip()
                if val in ('|', '|-', '>', '>-'):
                    parent[key] = ''
                    block = (indent, parent, key, [])
                elif val == '':
                    child = {}
                    parent[key] = child
                    stack.append((indent, child, parent, key))
                else:
                    parent[key] = unquote(val)

        if block is not None:
            block[1][block[2]] = '\n'.join(block[3])
        return root

    @classmethod
    def setUpClass(cls):
        cls.ci = cls.parse_yaml_subset((validate.ROOT / '.github/workflows/ci.yml').read_text(encoding='utf-8'))
        cls.action = cls.parse_yaml_subset(
            (validate.ROOT / '.github/actions/ccache/action.yml').read_text(encoding='utf-8'))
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


class CiImagesTest(unittest.TestCase):
    """Prebuilt CI image hashing, GHCR manifest inspection, and ci.yml wiring (stdlib only)."""
    PROFILED_JOBS = {
        'native-tests', 'apt-repo', 'host-linux-tests', 'agent',
        'linux-package', 'ros', 'ros-deb',
    }
    STOCK_CONTAINER_JOBS = {
        'linux-install': 'ubuntu:',
        'apt-install': 'ros:',
        'firmware': 'espressif/idf:',
        'firmware-package': 'espressif/idf:',
    }
    STOCK_RUNNER_JOBS = {'guide-preview', 'release', 'apt-publish', 'guide-deploy'}

    def test_ci_image_hash_and_ref_normalize_crlf_and_scope_files(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            (root / 'tools').mkdir()
            (root / 'tools/setup_linux.sh').write_bytes(b'#!/bin/sh\necho hi\n')
            (root / 'tools/ci.Dockerfile').write_bytes(b'FROM ubuntu:26.04\n')
            (root / 'tools/ros.Dockerfile').write_bytes(b'FROM ros:jazzy\n')
            with mock.patch.object(validate, 'ROOT', root):
                ci_h1 = validate.ci_image_hash('tools/ci.Dockerfile', epoch='2026-12')
                ros_h1 = validate.ci_image_hash('tools/ros.Dockerfile', epoch='2026-12')
                self.assertEqual(len(ci_h1), 12)
                self.assertRegex(ci_h1, r'^[0-9a-f]{12}$')

                # Monthly epoch rotation changes the hash; explicit epoch is deterministic.
                self.assertEqual(validate.ci_image_hash('tools/ci.Dockerfile', epoch='2026-12'), ci_h1)
                self.assertNotEqual(validate.ci_image_hash('tools/ci.Dockerfile', epoch='2027-01'), ci_h1)

                # CRLF normalization produces identical hashes.
                (root / 'tools/ci.Dockerfile').write_bytes(b'FROM ubuntu:26.04\r\n')
                self.assertEqual(validate.ci_image_hash('tools/ci.Dockerfile', epoch='2026-12'), ci_h1)

                # Changing ros.Dockerfile affects only ros.Dockerfile, not ci.Dockerfile.
                (root / 'tools/ros.Dockerfile').write_bytes(b'FROM ros:lyrical\n')
                self.assertEqual(validate.ci_image_hash('tools/ci.Dockerfile', epoch='2026-12'), ci_h1)
                self.assertNotEqual(validate.ci_image_hash('tools/ros.Dockerfile', epoch='2026-12'), ros_h1)

                # Changing setup_linux.sh rotates both.
                (root / 'tools/setup_linux.sh').write_bytes(b'#!/bin/sh\necho v2\n')
                self.assertNotEqual(validate.ci_image_hash('tools/ci.Dockerfile', epoch='2026-12'), ci_h1)
                spec = validate.CI_IMAGES[0]
                ref = validate.ci_image_ref(spec, 'TarunTom1', epoch='2026-12')
                self.assertTrue(ref.startswith('ghcr.io/taruntom1/drivelink-ci:base-ubuntu-26.04-'))

    def test_ci_image_manifest_arches_parses_index_single_and_errors(self):
        seen_headers = []

        def fake_fetch_index(url, headers):
            seen_headers.append((url, headers))
            if 'ghcr.io/token' in url:
                return 200, json.dumps({'token': 'tok'}).encode()
            return 200, json.dumps({
                'manifests': [
                    {'platform': {'os': 'linux', 'architecture': 'amd64'}},
                    {'platform': {'os': 'linux', 'architecture': 'arm64'}},
                    {'platform': {'os': 'unknown', 'architecture': 'unknown'}},
                ],
            }).encode()

        arches = validate.ci_image_manifest_arches('TarunTom1', 'host-ubuntu-26.04-abc',
                                                    token='ghs_secret', fetch=fake_fetch_index)
        self.assertEqual(arches, {'amd64', 'arm64'})
        self.assertTrue(seen_headers[0][1]['Authorization'].startswith('Basic '))
        self.assertEqual(seen_headers[1][1]['Authorization'], 'Bearer tok')

        def fake_fetch_single(url, headers):
            if 'ghcr.io/token' in url:
                self.assertNotIn('Authorization', headers)
                return 200, json.dumps({'token': 'anon'}).encode()
            if '/manifests/' in url:
                return 200, json.dumps({'config': {'digest': 'sha256:1234'}}).encode()
            return 200, json.dumps({'os': 'linux', 'architecture': 'amd64'}).encode()

        self.assertEqual(validate.ci_image_manifest_arches('taruntom1', 'base-tag', fetch=fake_fetch_single),
                         {'amd64'})

        # 401/403 on authenticated token request falls back to anonymous token fetch.
        token_attempts = []

        def fake_fetch_anon_fallback(url, headers):
            if 'ghcr.io/token' in url:
                token_attempts.append('Authorization' in headers)
                if 'Authorization' in headers:
                    return 403, b''
                return 200, json.dumps({'token': 'anon2'}).encode()
            return 404, b''

        self.assertEqual(
            validate.ci_image_manifest_arches('taruntom1', 'missing', token='bad', fetch=fake_fetch_anon_fallback),
            set(),
        )
        self.assertEqual(token_attempts, [True, False])

        # Only HTTP 404 returns empty set; network/5xx/malformed responses raise GhcrError.
        def fake_404(url, headers):
            if 'ghcr.io/token' in url:
                return 200, json.dumps({'token': 'anon'}).encode()
            return 404, b''

        self.assertEqual(validate.ci_image_manifest_arches('taruntom1', 'missing', fetch=fake_404), set())
        for err_fetch in (
            lambda u, h: (0, b''),
            lambda u, h: (502, b'bad gateway'),
            lambda u, h: (200, json.dumps({'token': 'anon'}).encode()) if 'token' in u else (500, b'err'),
            lambda u, h: (200, b'not-json'),
        ):
            with self.assertRaises(validate.GhcrError):
                validate.ci_image_manifest_arches('taruntom1', 'err', fetch=err_fetch)

    def test_ci_missing_images_scopes_selected_jobs_and_rebuilds_incomplete_multiarch(self):
        checked = []

        def fake_check(owner, tag):
            checked.append(tag)
            if tag.startswith('host-'):
                return {'amd64'}  # missing arm64 -> rebuild both amd64 and arm64 when allow_push=True
            if tag.startswith('base-'):
                return {'amd64'}
            return set()

        result = validate.ci_missing_images(
            'taruntom1',
            selected_jobs={'native-tests': True, 'host-linux-tests': True, 'ros': False},
            check_arches=fake_check,
            allow_push=True,
            epoch='2026-12',
        )
        self.assertEqual(len(checked), 2)
        self.assertTrue(result['build_images'])
        builds = result['missing_builds']['include']
        self.assertEqual([(b['key'], b['arch'], b['runner']) for b in builds], [
            ('image-host', 'amd64', 'ubuntu-latest'),
            ('image-host', 'arm64', 'ubuntu-24.04-arm'),
        ])
        self.assertEqual([m['key'] for m in result['missing_manifests']], ['image-host'])

        # An amd64-only PR does not fail or fall back when only arm64 is missing on GHCR.
        pr_amd64 = validate.ci_missing_images(
            'taruntom1',
            selected_jobs={'native-tests': True, 'host-linux-tests': True},
            selected_arches=['amd64'],
            check_arches=fake_check,
            allow_push=False,
            epoch='2026-12',
        )
        self.assertFalse(pr_amd64['build_images'])
        self.assertTrue(pr_amd64['images']['image-host'].startswith('ghcr.io/'))

        # A PR missing its required arch falls back cleanly to the stock image without pushing.
        pr_fallback = validate.ci_missing_images(
            'taruntom1',
            selected_jobs={'native-tests': True, 'host-linux-tests': True},
            selected_arches=['amd64'],
            check_arches=lambda owner, tag: set(),
            allow_push=False,
            epoch='2026-12',
        )
        self.assertFalse(pr_fallback['build_images'])
        self.assertEqual(pr_fallback['images']['image-base'], 'ubuntu:26.04')
        self.assertEqual(pr_fallback['images']['image-host'], 'ubuntu:26.04')

        # --stock emits stock images without querying GHCR.
        called = []
        stock_res = validate.ci_missing_images(
            'taruntom1',
            check_arches=lambda owner, tag: called.append(tag) or set(),
            stock=True,
        )
        self.assertEqual(called, [])
        self.assertFalse(stock_res['build_images'])
        self.assertEqual(stock_res['images']['image-base'], 'ubuntu:26.04')
        self.assertEqual(stock_res['images']['image-ros-jazzy'], 'ros:jazzy')

        complete = validate.ci_missing_images(
            'taruntom1',
            selected_jobs={'native-tests': True},
            check_arches=lambda owner, tag: {'amd64'},
            epoch='2026-12',
        )
        self.assertFalse(complete['build_images'])
        self.assertEqual(complete['missing_builds'], {'include': []})
        self.assertEqual(complete['missing_manifests'], [])

    def test_ci_images_cli_prints_json(self):
        out = ReportTest.Output()
        with mock.patch('sys.stdout', out):
            code = validate.main(['--ci-images', '--owner', 'TarunTom1', '--image-epoch', '2026-12'])
        self.assertEqual(code, 0)
        payload = json.loads(out.getvalue())
        self.assertEqual(set(payload['images']), {spec.key for spec in validate.CI_IMAGES})

        out = ReportTest.Output()
        with mock.patch('sys.stdout', out):
            code = validate.main(['--ci-images', '--owner', 'TarunTom1', '--stock'])
        self.assertEqual(code, 0)
        self.assertEqual(json.loads(out.getvalue())['images']['image-base'], 'ubuntu:26.04')

        out = ReportTest.Output()
        with mock.patch('sys.stdout', out), \
                mock.patch.object(validate, 'ci_image_manifest_arches', return_value={'amd64', 'arm64'}):
            code = validate.main([
                '--ci-images', '--owner', 'taruntom1', '--check-ghcr',
                '--jobs-json', json.dumps({'jobs': {'native-tests': True}, 'arches': ['amd64']}),
            ])
        self.assertEqual(code, 0)
        payload = json.loads(out.getvalue())
        self.assertFalse(payload['build_images'])

        err = io.StringIO()
        with mock.patch('sys.stderr', err), \
                mock.patch.object(validate, 'ci_image_manifest_arches', side_effect=validate.GhcrError('boom')):
            code = validate.main([
                '--ci-images', '--owner', 'taruntom1', '--check-ghcr',
                '--jobs-json', json.dumps({'jobs': {'native-tests': True}}),
            ])
        self.assertEqual(code, 1)
        self.assertIn('boom', err.getvalue())

    def test_workflow_uses_prebuilt_images_and_keeps_stock_jobs_clean(self):
        raw_text = (validate.ROOT / '.github/workflows/ci.yml').read_text(encoding='utf-8')
        ci = WorkflowCacheTest.parse_yaml_subset(raw_text)
        jobs = ci['jobs']

        changes = jobs['changes']
        self.assertEqual(changes['permissions']['packages'], 'read')
        for spec in validate.CI_IMAGES:
            self.assertIn(spec.key, changes['outputs'])
        for out_key in ('build_images', 'missing_image_builds', 'missing_image_manifests'):
            self.assertIn(out_key, changes['outputs'])
        changes_run = '\n'.join(str(s.get('run', '')) for s in changes['steps'])
        self.assertIn('--ci-images', changes_run)
        self.assertIn('--check-ghcr', changes_run)
        self.assertIn('--allow-push', changes_run)
        self.assertIn('--stock', changes_run)

        for img_job in ('images-build', 'images'):
            self.assertEqual(jobs[img_job]['permissions']['packages'], 'write')
            self.assertGreater(int(jobs[img_job]['timeout-minutes']), 0)
            self.assertIn("github.event_name != 'pull_request'", str(jobs[img_job].get('if', '')))
            self.assertIn("!startsWith(github.ref, 'refs/tags/v')", str(jobs[img_job].get('if', '')))
        build_run = '\n'.join(str(s.get('run', '')) for s in jobs['images-build']['steps'])
        self.assertIn("'imagetools', 'inspect'", build_run)
        images_run = '\n'.join(str(s.get('run', '')) for s in jobs['images']['steps'])
        self.assertIn("'imagetools', 'inspect'", images_run)
        self.assertIn('imagetools', images_run)
        self.assertTrue(any("needs.images-build.result != 'success'" in str(s.get('if', ''))
                            for s in jobs['images']['steps']))

        for job in self.PROFILED_JOBS:
            spec = jobs[job]
            self.assertIn('needs.changes.outputs', spec.get('container', ''), job)
            steps = spec['steps']
            bootstrap = next((s for s in steps if s.get('name') == 'Bootstrap git for the checkout'), None)
            self.assertIsNotNone(bootstrap, job)
            self.assertIn("!startsWith(needs.changes.outputs", bootstrap.get('if', ''), job)
            self.assertIn("'ghcr.io/'", bootstrap.get('if', ''), job)
            script = '\n'.join(str(s.get('run', '')) for s in steps)
            self.assertIn('tools/setup_linux.sh --check', script, job)
            self.assertIn('tools/setup_linux.sh ', script, job)
            self.assertIn("startsWith(needs.changes.outputs", script, job)

        for job, prefix in self.STOCK_CONTAINER_JOBS.items():
            self.assertTrue(jobs[job].get('container', '').startswith(prefix), job)
            self.assertNotIn('images', str(jobs[job].get('needs', '')), job)
        for job in self.STOCK_RUNNER_JOBS:
            self.assertNotIn('container', jobs[job], job)
            self.assertNotIn('images', str(jobs[job].get('needs', '')), job)

        # Compute transitive descendants of `images` from ci.yml `needs:` (stdlib only).
        needs_map = {}
        current = None
        collecting = False
        buf = []
        for raw in raw_text.splitlines():
            stripped = raw.strip()
            if not stripped or stripped.startswith('#'):
                continue
            indent = len(raw) - len(raw.lstrip(' '))
            if indent == 2 and stripped.endswith(':'):
                current = stripped[:-1]
                needs_map[current] = []
                collecting = False
            elif current and indent == 4 and stripped.startswith('needs:'):
                val = stripped.partition(':')[2].strip()
                if val.startswith('[') and ']' not in val:
                    collecting = True
                    buf = [val.lstrip('[')]
                elif val.startswith('['):
                    needs_map[current] = [x.strip() for x in val[1:-1].split(',') if x.strip()]
                elif val:
                    needs_map[current] = [val]
            elif current and collecting:
                buf.append(stripped)
                if ']' in stripped:
                    joined = ' '.join(buf).rstrip(']')
                    needs_map[current] = [x.strip() for x in joined.split(',') if x.strip()]
                    collecting = False

        descendants = set()
        frontier = {'images'}
        while frontier:
            nxt = {job for job, deps in needs_map.items() if set(deps) & frontier and job not in descendants}
            descendants |= nxt
            frontier = nxt
        self.assertEqual(
            descendants,
            self.PROFILED_JOBS | {'linux-install', 'apt-install', 'guide-preview',
                                  'release', 'apt-publish', 'guide-deploy'},
        )
        for job in descendants:
            cond = str(jobs[job].get('if', ''))
            self.assertIn('always() && !failure() && !cancelled()', cond, job)
            self.assertNotIn("contains(needs.*.result, 'skipped')", cond, job)
            for dep in needs_map[job]:
                if dep not in ('changes', 'images'):
                    self.assertIn(f"needs.{dep}.result == 'success'", cond, (job, dep))


class SchedulerTest(unittest.TestCase):
    """Fake-step scheduler tests for --concurrency {serial,builds,full}, after, locks, and fail-fast."""

    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.root = Path(folder.name)
        self.out = self.root / 'build' / 'validate'
        self.shared_passes = self.root / 'shared' / 'passes.json'
        self.source = {'revision': 'c' * 40, 'dirty': False, 'worktree': str(self.root)}

    def py_step(self, title, code='pass', *, kind='test'):
        return validate.Step(title, [sys.executable, '-c', code], cwd=self.root, kind=kind)

    def run_scheduler(self, checks, args, *, step_hook=None, ci=False, fingerprint_fn=None):
        stdout = ReportTest.Output()

        def tracked_run_step(name, step, log, verbose, *, line_prefix=None, console_lock=None):
            if step_hook is not None:
                step_hook(name, step)
            return REAL_RUN_STEP(name, step, log, verbose, line_prefix=line_prefix, console_lock=console_lock)

        fp = fingerprint_fn or (lambda check: f'fp-{check.name}')
        with mock.patch.object(validate, 'ROOT', self.root), \
                mock.patch.object(validate, 'OUT', self.out), \
                mock.patch.object(validate, 'WINDOWS', False), \
                mock.patch.object(validate, 'GROUPS', False), \
                mock.patch.object(validate, 'CI', ci), \
                mock.patch.object(validate, 'CHECKS', checks), \
                mock.patch.object(validate, 'revision', return_value='ccccccc'), \
                mock.patch.object(validate, 'source_snapshot', return_value=dict(self.source)), \
                mock.patch.object(validate, 'shared_passes_path', return_value=self.shared_passes), \
                mock.patch.object(validate, 'fingerprint', side_effect=fp), \
                mock.patch.object(validate, 'run_step', side_effect=tracked_run_step), \
                mock.patch('sys.stdout', stdout):
            code = validate.main(list(args))
        report = json.loads((self.out / 'summary.json').read_text(encoding='utf-8'))
        summary_txt = (self.out / 'summary.txt').read_text(encoding='utf-8')
        return code, report, stdout.getvalue(), summary_txt

    @staticmethod
    def assert_no_test_overlaps(test_case, report):
        intervals = []
        for record in report['checks']:
            for step in record.get('steps') or []:
                if step.get('kind') == 'test':
                    intervals.append((record['name'], step['title'], step['started_at'], step['finished_at']))
        intervals.sort(key=lambda item: (item[2], item[3]))
        for i in range(1, len(intervals)):
            prev_name, prev_title, _, prev_end = intervals[i - 1]
            cur_name, cur_title, cur_start, _ = intervals[i]
            test_case.assertGreaterEqual(
                cur_start, prev_end,
                f'test steps overlapped: {prev_name}/{prev_title} ended {prev_end}, '
                f'{cur_name}/{cur_title} started {cur_start}',
            )

    def test_step_kind_defaults_to_test_and_validates(self):
        self.assertEqual(validate.Step('s', ['x']).kind, 'test')
        self.assertEqual(validate.Step('s', ['x'], kind='build').kind, 'build')
        with self.assertRaises(ValueError):
            validate.Step('s', ['x'], kind='invalid')

    def test_real_checks_after_locks_and_step_kinds(self):
        by_name = {c.name: c for c in validate.CHECKS}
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

        for check in validate.CHECKS:
            visit(check.name)

        with mock.patch.object(validate, 'need_yaml'), \
                mock.patch.object(validate, 'need'), \
                mock.patch.object(validate, 'need_docker'), \
                mock.patch.object(validate, 'WINDOWS', False), \
                mock.patch.object(validate, 'CI', False), \
                mock.patch.object(validate, 'linux_probe', return_value=None), \
                mock.patch.object(validate, 'find_ccache', return_value=None), \
                mock.patch.object(validate, 'idf_env', return_value={'IDF_PATH': '/idf'}), \
                mock.patch.object(validate, 'fw_version_matches', return_value=True), \
                mock.patch.object(validate.Path, 'is_dir', return_value=True), \
                mock.patch.dict(sys.modules, {'package_linux': mock.Mock(
                    os_release=mock.Mock(return_value=('ubuntu', '26.04')),
                    gui_supported=mock.Mock(return_value=True))}), \
                mock.patch.dict(sys.modules, {'version': mock.Mock(full=mock.Mock(return_value='0.3.2'))}):
            self.assertTrue(all(s.kind == 'test' for s in validate.plan_gen('4')))
            self.assertEqual([s.kind for s in validate.plan_native('4')], ['build', 'build', 'test'])
            self.assertEqual([s.kind for s in validate.plan_host('linux', 'linux', '4')],
                             ['build', 'build', 'test', 'test', 'test'])
            self.assertEqual([s.kind for s in validate.plan_agent('4')], ['build', 'build', 'test'])
            self.assertEqual([s.kind for s in validate.plan_deb('4')], ['build', 'test', 'build'])
            self.assertEqual([s.kind for s in validate.plan_apt_repo('4')], ['build', 'test'])
            self.assertEqual([s.kind for s in validate.plan_ros('4')], ['build', 'build', 'test'])
            self.assertEqual([s.kind for s in validate.plan_ros_jazzy('4')],
                             ['build', 'build', 'build', 'test'])
            self.assertEqual([s.kind for s in validate.plan_ros_deb('4')],
                             ['build', 'build', 'build', 'build'])
            self.assertEqual([s.kind for s in validate.plan_ros_deb_install('4')],
                             ['build', 'test', 'build', 'build', 'test', 'test'])
            self.assertEqual([s.kind for s in validate.idf_build('firmware/targets/esp32s3')('4')], ['build'])
            self.assertEqual([s.kind for s in validate.plan_fw_package('4')], ['build', 'build'])
            self.assertEqual([s.kind for s in validate.plan_guide('4')], ['test', 'build', 'test'])

        with mock.patch.object(validate, 'WINDOWS', True), \
                mock.patch.object(validate, 'plan_host_win'), \
                mock.patch.object(validate.shutil, 'which', return_value='C:/ISCC.exe'), \
                mock.patch.object(validate, 'find_ccache', return_value=None), \
                mock.patch.dict(validate.os.environ, {'PATH': ''}, clear=True):
            self.assertEqual([s.kind for s in validate.plan_installer('4')], ['build', 'test', 'build'])

        with mock.patch.object(validate, 'CI', True), \
                mock.patch.object(validate, 'need_docker'):
            self.assertEqual([s.kind for s in validate.plan_ros_deb('4')], ['build'])
            self.assertEqual([s.kind for s in validate.plan_ros_deb_install('4')], ['test'])

    def test_builds_mode_overlaps_builds_up_to_max_and_never_overlaps_tests(self):
        checks = [
            validate.Check(name, '', lambda _jobs, n=name: [
                self.py_step('build', "import time; time.sleep(0.05)", kind='build'),
                self.py_step('test', "import time; time.sleep(0.05)", kind='test'),
            ])
            for name in ('a', 'b', 'c')
        ]
        lock = threading.Lock()
        build_barrier = threading.Barrier(2, timeout=5)
        stdout = ReportTest.Output()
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

        with mock.patch.object(validate, 'ROOT', self.root), \
                mock.patch.object(validate, 'OUT', self.out), \
                mock.patch.object(validate, 'WINDOWS', False), \
                mock.patch.object(validate, 'GROUPS', False), \
                mock.patch.object(validate, 'CI', False), \
                mock.patch.object(validate, 'CHECKS', checks), \
                mock.patch.object(validate, 'revision', return_value='ccccccc'), \
                mock.patch.object(validate, 'source_snapshot', return_value=dict(self.source)), \
                mock.patch.object(validate, 'shared_passes_path', return_value=self.shared_passes), \
                mock.patch.object(validate, 'fingerprint', side_effect=lambda c: f'fp-{c.name}'), \
                mock.patch.object(validate, 'run_step', side_effect=counting_run_step), \
                mock.patch('sys.stdout', stdout):
            code = validate.main(['full', '--concurrency', 'builds', '--max-builds', '2'])

        self.assertEqual(code, 0)
        self.assertEqual(peaks['build'], 2)
        self.assertEqual(peaks['test'], 1)
        report = json.loads((self.out / 'summary.json').read_text(encoding='utf-8'))
        self.assertEqual(report['concurrency'], 'builds')
        self.assert_no_test_overlaps(self, report)

    def test_full_mode_overlaps_tests_while_capping_builds(self):
        checks = [
            validate.Check(name, '', lambda _jobs: [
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

        with mock.patch.object(validate, 'ROOT', self.root), \
                mock.patch.object(validate, 'OUT', self.out), \
                mock.patch.object(validate, 'WINDOWS', False), \
                mock.patch.object(validate, 'GROUPS', False), \
                mock.patch.object(validate, 'CI', False), \
                mock.patch.object(validate, 'CHECKS', checks), \
                mock.patch.object(validate, 'revision', return_value='ccccccc'), \
                mock.patch.object(validate, 'source_snapshot', return_value=dict(self.source)), \
                mock.patch.object(validate, 'shared_passes_path', return_value=self.shared_passes), \
                mock.patch.object(validate, 'fingerprint', side_effect=lambda c: f'fp-{c.name}'), \
                mock.patch.object(validate, 'run_step', side_effect=counting_run_step), \
                mock.patch('sys.stdout', ReportTest.Output()):
            code = validate.main(['full', '--concurrency', 'full', '--max-builds', '2'])

        self.assertEqual(code, 0)
        self.assertLessEqual(peaks['build'], 2)
        self.assertGreaterEqual(peaks['test'], 2)
        report = json.loads((self.out / 'summary.json').read_text(encoding='utf-8'))
        self.assertEqual(report['concurrency'], 'full')

    def test_serial_mode_never_overlaps_and_keeps_order(self):
        checks = [
            validate.Check(name, '', lambda _jobs: [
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

        with mock.patch.object(validate, 'ROOT', self.root), \
                mock.patch.object(validate, 'OUT', self.out), \
                mock.patch.object(validate, 'WINDOWS', False), \
                mock.patch.object(validate, 'GROUPS', False), \
                mock.patch.object(validate, 'CI', False), \
                mock.patch.object(validate, 'CHECKS', checks), \
                mock.patch.object(validate, 'revision', return_value='ccccccc'), \
                mock.patch.object(validate, 'source_snapshot', return_value=dict(self.source)), \
                mock.patch.object(validate, 'shared_passes_path', return_value=self.shared_passes), \
                mock.patch.object(validate, 'fingerprint', side_effect=lambda c: f'fp-{c.name}'), \
                mock.patch.object(validate, 'run_step', side_effect=counting_run_step), \
                mock.patch('sys.stdout', ReportTest.Output()):
            code = validate.main(['full', '--concurrency', 'serial'])

        self.assertEqual(code, 0)
        self.assertEqual(peak, 1)
        self.assertEqual(seen, [
            ('first', 'build'), ('first', 'test'),
            ('second', 'build'), ('second', 'test'),
            ('third', 'build'), ('third', 'test'),
        ])

    def test_after_rules_and_unselected_or_reused_dependencies(self):
        checks = [
            validate.Check('deb', '', lambda _j: [self.py_step('pkg', "import time; time.sleep(0.05)", kind='build')]),
            validate.Check('ros-deb', '', lambda _j: [self.py_step('bloom', "import time; time.sleep(0.05)", kind='build')]),
            validate.Check('apt-repo', '', lambda _j: [self.py_step('repo', kind='build')], after=('deb',)),
            validate.Check('ros-deb-install', '', lambda _j: [self.py_step('inst', kind='build')],
                           after=('deb', 'ros-deb')),
        ]
        code, report, _, _ = self.run_scheduler(checks, ['full', '--concurrency', 'builds', '--max-builds', '4'])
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
            checks, ['--only', 'apt-repo', '--force', '--concurrency', 'builds'])
        self.assertEqual(code_only, 0)
        self.assertEqual({r['name']: r['status'] for r in rep_only['checks']}['apt-repo'], 'passed')

        # Reused dependencies do not block a changed downstream check.
        code_reused, rep_reused, _, _ = self.run_scheduler(
            checks, ['--only', 'deb', 'apt-repo', '--concurrency', 'builds'],
            fingerprint_fn=lambda c: 'fp-deb' if c.name == 'deb' else 'fp-apt-v2',
        )
        self.assertEqual(code_reused, 0)
        statuses = {r['name']: r['status'] for r in rep_reused['checks']}
        self.assertEqual(statuses['deb'], 'reused')
        self.assertEqual(statuses['apt-repo'], 'passed')

        # Cyclic dependencies raise RuntimeError instead of hanging.
        cyclic = [
            validate.Check('x', '', lambda _j: [self.py_step('s', kind='build')], after=('y',)),
            validate.Check('y', '', lambda _j: [self.py_step('s', kind='build')], after=('x',)),
        ]
        with self.assertRaises(RuntimeError):
            self.run_scheduler(cyclic, ['full', '--force', '--concurrency', 'builds'])

    def test_locks_serialize_shared_resources_while_allowing_unrelated_overlap(self):
        checks = [
            validate.Check('fw-s3', '', lambda _j: [self.py_step('idf', "import time; time.sleep(0.05)", kind='build')],
                           locks=('firmware/targets/esp32s3/build',)),
            validate.Check('fw-nolog', '', lambda _j: [self.py_step('idf', kind='build')]),
            validate.Check('fw-s3-package', '', lambda _j: [self.py_step('idf', kind='build')],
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
                if name in ('fw-s3', 'fw-nolog') and not paired['done']:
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

        with mock.patch.object(validate, 'ROOT', self.root), \
                mock.patch.object(validate, 'OUT', self.out), \
                mock.patch.object(validate, 'WINDOWS', False), \
                mock.patch.object(validate, 'GROUPS', False), \
                mock.patch.object(validate, 'CI', False), \
                mock.patch.object(validate, 'CHECKS', checks), \
                mock.patch.object(validate, 'revision', return_value='ccccccc'), \
                mock.patch.object(validate, 'source_snapshot', return_value=dict(self.source)), \
                mock.patch.object(validate, 'shared_passes_path', return_value=self.shared_passes), \
                mock.patch.object(validate, 'fingerprint', side_effect=lambda c: f'fp-{c.name}'), \
                mock.patch.object(validate, 'run_step', side_effect=counting_run_step), \
                mock.patch('sys.stdout', ReportTest.Output()):
            code = validate.main(['full', '--concurrency', 'builds', '--max-builds', '3'])

        self.assertEqual(code, 0)
        self.assertEqual(peak_locked, 1)
        self.assertTrue(paired['done'])

    def test_fail_fast_in_builds_cancels_unstarted_and_lets_running_step_finish(self):
        checks = [
            validate.Check('a', '', lambda _j: [self.py_step('s', 'import sys; sys.exit(2)', kind='build')]),
            validate.Check('b', '', lambda _j: [self.py_step('s', 'import time; time.sleep(0.15)', kind='build')]),
            validate.Check('c', '', lambda _j: [self.py_step('s', 'pass', kind='build')]),
        ]
        started_ab = threading.Barrier(2, timeout=5)

        def sync_run_step(name, step, log, verbose, *, line_prefix=None, console_lock=None):
            if name in ('a', 'b'):
                started_ab.wait()
            return REAL_RUN_STEP(name, step, log, verbose, line_prefix=line_prefix, console_lock=console_lock)

        with mock.patch.object(validate, 'ROOT', self.root), \
                mock.patch.object(validate, 'OUT', self.out), \
                mock.patch.object(validate, 'WINDOWS', False), \
                mock.patch.object(validate, 'GROUPS', False), \
                mock.patch.object(validate, 'CI', False), \
                mock.patch.object(validate, 'CHECKS', checks), \
                mock.patch.object(validate, 'revision', return_value='ccccccc'), \
                mock.patch.object(validate, 'source_snapshot', return_value=dict(self.source)), \
                mock.patch.object(validate, 'shared_passes_path', return_value=self.shared_passes), \
                mock.patch.object(validate, 'fingerprint', side_effect=lambda c: f'fp-{c.name}'), \
                mock.patch.object(validate, 'run_step', side_effect=sync_run_step), \
                mock.patch('sys.stdout', ReportTest.Output()):
            code = validate.main(['full', '--concurrency', 'builds', '--max-builds', '2', '--fail-fast'])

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
        checks = [
            validate.Check('slow', '', lambda _j: [self.py_step('s', "print('slow line')", kind='build')]),
            validate.Check('fast', '', lambda _j: [self.py_step('s', "print('fast line')", kind='build')]),
        ]

        def ordered_run_step(name, step, log, verbose, *, line_prefix=None, console_lock=None):
            if name == 'slow':
                self.assertTrue(fast_done.wait(timeout=5))
            try:
                return REAL_RUN_STEP(name, step, log, verbose, line_prefix=line_prefix, console_lock=console_lock)
            finally:
                if name == 'fast':
                    fast_done.set()

        stdout = ReportTest.Output()
        with mock.patch.object(validate, 'ROOT', self.root), \
                mock.patch.object(validate, 'OUT', self.out), \
                mock.patch.object(validate, 'WINDOWS', False), \
                mock.patch.object(validate, 'GROUPS', False), \
                mock.patch.object(validate, 'CI', False), \
                mock.patch.object(validate, 'CHECKS', checks), \
                mock.patch.object(validate, 'revision', return_value='ccccccc'), \
                mock.patch.object(validate, 'source_snapshot', return_value=dict(self.source)), \
                mock.patch.object(validate, 'shared_passes_path', return_value=self.shared_passes), \
                mock.patch.object(validate, 'fingerprint', side_effect=lambda c: f'fp-{c.name}'), \
                mock.patch.object(validate, 'run_step', side_effect=ordered_run_step), \
                mock.patch('sys.stdout', stdout):
            code = validate.main(['full', '--concurrency', 'builds', '--max-builds', '2', '-v'])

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

    def test_ci_defaults_to_serial_and_cli_overrides_work(self):
        checks = [validate.Check('gen', '', lambda _j: [self.py_step('s')])]
        with mock.patch.object(validate, 'CI', False):
            self.assertEqual(validate.default_concurrency(), 'builds')
        with mock.patch.object(validate, 'CI', True):
            self.assertEqual(validate.default_concurrency(), 'serial')

        _, rep_ci, _, _ = self.run_scheduler(checks, ['full'], ci=True)
        self.assertEqual(rep_ci['concurrency'], 'serial')
        self.assertEqual(rep_ci['checks'][0]['concurrency'], 'serial')

        _, rep_override, _, _ = self.run_scheduler(checks, ['full', '--concurrency', 'full', '--force'], ci=True)
        self.assertEqual(rep_override['concurrency'], 'full')
        self.assertEqual(rep_override['checks'][0]['concurrency'], 'full')

        with mock.patch('sys.stderr', io.StringIO()), self.assertRaises(SystemExit):
            self.run_scheduler(checks, ['full', '--max-builds', '0'])

    def test_concurrent_state_passes_and_report_writes_preserve_all_checks(self):
        names = [f'c{i}' for i in range(6)]
        checks = [validate.Check(n, '', lambda _j, name=n: [self.py_step('s', f"print('{name}')")]) for n in names]
        code, report, _, summary_txt = self.run_scheduler(
            checks, ['full', '--concurrency', 'full', '--max-builds', '4'])
        self.assertEqual(code, 0)
        self.assertEqual([r['name'] for r in report['checks']], names)
        self.assertTrue(all(r['status'] == 'passed' for r in report['checks']))
        state = json.loads((self.out / 'state.json').read_text(encoding='utf-8'))
        self.assertEqual(set(state), set(names))
        passes = json.loads(self.shared_passes.read_text(encoding='utf-8'))['passes']
        self.assertEqual(set(passes), set(names))
        for name in names:
            self.assertIn(f'  {name:<11} pass', summary_txt)

    def test_worker_non_failed_exception_releases_slot_and_reports_failure(self):
        checks = [
            validate.Check('boom', '', lambda _j: [self.py_step('s', kind='build')]),
            validate.Check('after_boom', '', lambda _j: [self.py_step('s', kind='build')]),
        ]

        def flaky_run_step(name, step, log, verbose, *, line_prefix=None, console_lock=None):
            if name == 'boom':
                raise OSError('spawn error')
            return REAL_RUN_STEP(name, step, log, verbose, line_prefix=line_prefix, console_lock=console_lock)

        with mock.patch.object(validate, 'ROOT', self.root), \
                mock.patch.object(validate, 'OUT', self.out), \
                mock.patch.object(validate, 'WINDOWS', False), \
                mock.patch.object(validate, 'GROUPS', False), \
                mock.patch.object(validate, 'CI', False), \
                mock.patch.object(validate, 'CHECKS', checks), \
                mock.patch.object(validate, 'revision', return_value='ccccccc'), \
                mock.patch.object(validate, 'source_snapshot', return_value=dict(self.source)), \
                mock.patch.object(validate, 'shared_passes_path', return_value=self.shared_passes), \
                mock.patch.object(validate, 'fingerprint', side_effect=lambda c: f'fp-{c.name}'), \
                mock.patch.object(validate, 'run_step', side_effect=flaky_run_step), \
                mock.patch('sys.stdout', ReportTest.Output()):
            code = validate.main(['full', '--concurrency', 'builds', '--max-builds', '1'])

        self.assertEqual(code, 1)
        report = json.loads((self.out / 'summary.json').read_text(encoding='utf-8'))
        by_name = {r['name']: r for r in report['checks']}
        self.assertEqual(by_name['boom']['status'], 'failed')
        self.assertIn('spawn error', by_name['boom']['failure_reason'])
        self.assertEqual(by_name['after_boom']['status'], 'passed')

    def test_fail_fast_parity_with_unavailable_and_reused_checks(self):
        def plan_unavail(_jobs):
            raise validate.Unavailable('missing tool')

        results = {}
        for mode in ('serial', 'builds', 'full'):
            shared = self.root / f'shared-{mode}' / 'passes.json'
            out = self.root / f'out-{mode}'
            checks = [
                validate.Check('a', '', lambda _j: [self.py_step('s', kind='build')]),
                validate.Check('b', '', plan_unavail),
                validate.Check('c', '', lambda _j: [self.py_step('s', kind='build')]),
                validate.Check('d', '', lambda _j: [self.py_step('s', kind='build')]),
            ]
            # Seed a shared pass for 'c'.
            validate.record_shared_pass('c', 'fp-c', {'execution': {'source': dict(self.source)}}, path=shared)
            with mock.patch.object(validate, 'ROOT', self.root), \
                    mock.patch.object(validate, 'OUT', out), \
                    mock.patch.object(validate, 'WINDOWS', False), \
                    mock.patch.object(validate, 'GROUPS', False), \
                    mock.patch.object(validate, 'CI', False), \
                    mock.patch.object(validate, 'CHECKS', checks), \
                    mock.patch.object(validate, 'revision', return_value='ccccccc'), \
                    mock.patch.object(validate, 'source_snapshot', return_value=dict(self.source)), \
                    mock.patch.object(validate, 'shared_passes_path', return_value=shared), \
                    mock.patch.object(validate, 'fingerprint', side_effect=lambda c: f'fp-{c.name}'), \
                    mock.patch('sys.stdout', ReportTest.Output()):
                code = validate.main(['full', '--concurrency', mode, '--fail-fast'])
            self.assertEqual(code, 1)
            report = json.loads((out / 'summary.json').read_text(encoding='utf-8'))
            results[mode] = {r['name']: r['status'] for r in report['checks']}

        expected = {'a': 'passed', 'b': 'unavailable', 'c': 'reused', 'd': 'skipped_after_failure'}
        for mode in ('serial', 'builds', 'full'):
            self.assertEqual(results[mode], expected, mode)

    def test_windows_deps_cache_serializes_host_win_and_installer(self):
        hw = validate.Check('host-win', '', lambda _j: [])
        inst = validate.Check('installer', '', lambda _j: [])
        with mock.patch.object(validate, 'WINDOWS', True), \
                mock.patch.dict(validate.os.environ, {'DRIVELINK_DEPS_CACHE': 'C:/deps'}, clear=False):
            self.assertIn('win-deps', validate._effective_locks(hw))
            self.assertIn('win-deps', validate._effective_locks(inst))
        with mock.patch.object(validate, 'WINDOWS', True), \
                mock.patch.dict(validate.os.environ, {'DRIVELINK_DEPS_CACHE': ''}, clear=False):
            self.assertNotIn('win-deps', validate._effective_locks(hw))
            self.assertNotIn('win-deps', validate._effective_locks(inst))


if __name__ == '__main__':
    unittest.main()
