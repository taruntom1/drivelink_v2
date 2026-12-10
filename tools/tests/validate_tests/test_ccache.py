"""Tests for ccache and WSL/FetchContent cache environment configuration."""
import os
from pathlib import Path
import sys
import tempfile
import unittest
from unittest import mock

from ._helpers import Output
from validation import cli, config, plans, runner, toolchains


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
            self.assertIsNone(toolchains.find_ccache(base_env, windows=True))
            disabled = toolchains.ccache_env(base_env, windows=True)
            self.assertEqual(disabled['CCACHE_DISABLE'], '1')
            self.assertNotIn('CMAKE_CXX_COMPILER_LAUNCHER', disabled)
            self.assertEqual(runner.check_ccache_status('host-win', [config.Step('b', ['cmake'], env=disabled)]), 'off')

            # Install pinned ccache.exe -> picked up exclusively.
            pinned = local / 'drivelink' / 'tools' / f'ccache-{config.CCACHE_WIN_VERSION}' / 'ccache.exe'
            pinned.parent.mkdir(parents=True)
            pinned.write_bytes(b'pinned')
            self.assertEqual(toolchains.find_ccache(base_env, windows=True), pinned.as_posix())
            enabled = toolchains.ccache_env(base_env, basedir=root / 'wt', windows=True)
            self.assertEqual(enabled['CMAKE_C_COMPILER_LAUNCHER'], pinned.as_posix())
            self.assertEqual(enabled['CMAKE_CXX_COMPILER_LAUNCHER'], pinned.as_posix())
            self.assertEqual(enabled['CCACHE_DIR'], str(local / 'drivelink' / 'ccache'))
            self.assertEqual(enabled['CCACHE_BASEDIR'], str(root / 'wt'))
            self.assertEqual(enabled['CCACHE_NOHASHDIR'], '1')
            self.assertEqual(enabled['CCACHE_COMPILERCHECK'], 'content')
            self.assertEqual(enabled['CCACHE_MAXSIZE'], config.CCACHE_LOCAL_MAXSIZE)
            self.assertEqual(runner.check_ccache_status('host-win', [config.Step('b', ['cmake'], env=enabled)]), 'on')

    def test_ccache_env_respects_overrides_and_disable_flag(self):
        with tempfile.TemporaryDirectory() as folder:
            local = Path(folder)
            pinned = local / 'drivelink' / 'tools' / f'ccache-{config.CCACHE_WIN_VERSION}' / 'ccache.exe'
            pinned.parent.mkdir(parents=True)
            pinned.write_bytes(b'pinned')
            env = {'LOCALAPPDATA': str(local), 'CCACHE_MAXSIZE': '750M', 'CCACHE_DIR': str(local / 'ci-cache')}
            enabled = toolchains.ccache_env(env, windows=True)
            self.assertEqual(enabled['CCACHE_MAXSIZE'], '750M')
            self.assertEqual(enabled['CCACHE_DIR'], str(local / 'ci-cache'))
            disabled = toolchains.ccache_env({'LOCALAPPDATA': str(local), 'CCACHE_DISABLE': '1'}, windows=True)
            self.assertEqual(disabled['CCACHE_DISABLE'], '1')
            self.assertNotIn('CMAKE_CXX_COMPILER_LAUNCHER', disabled)

    def test_native_linux_plan_host_and_agent_pass_fetchcontent_cache_when_set(self):
        steps = plans.plan_host('linux', 'linux', '4', env={'DRIVELINK_DEPS_CACHE': '/cache/deps'})
        self.assertIn('-DFETCHCONTENT_BASE_DIR=/cache/deps', steps[0].argv)
        steps_no_deps = plans.plan_host('linux', 'linux', '4', env={})
        self.assertFalse(any(arg.startswith('-DFETCHCONTENT_BASE_DIR=') for arg in steps_no_deps[0].argv))

        with mock.patch.object(config, 'WINDOWS', False), \
                mock.patch.object(toolchains, 'linux_probe', return_value=None), \
                mock.patch.object(toolchains, 'find_ccache', return_value='/usr/bin/ccache'), \
                mock.patch.dict(os.environ, {'HOME': '/home/u', 'DRIVELINK_DEPS_CACHE': '/cache/deps'}, clear=True):
            agent_steps = plans.plan_agent('4')
        self.assertIn('-DFETCHCONTENT_BASE_DIR=/cache/deps', agent_steps[0].argv)
        self.assertEqual(agent_steps[0].env['CMAKE_CXX_COMPILER_LAUNCHER'], '/usr/bin/ccache')

        with mock.patch.object(config, 'WINDOWS', False), \
                mock.patch.object(toolchains, 'linux_probe', return_value=None), \
                mock.patch.object(toolchains, 'find_ccache', return_value=None), \
                mock.patch.dict(os.environ, {}, clear=True):
            agent_plain = plans.plan_agent('4')
        self.assertFalse(any(arg.startswith('-DFETCHCONTENT_BASE_DIR=') for arg in agent_plain[0].argv))
        self.assertEqual(runner.check_ccache_status('agent', agent_plain), 'off')

    def test_plan_host_normalizes_windows_deps_cache_to_posix(self):
        with mock.patch.object(config, 'WINDOWS', True):
            steps = plans.plan_host('windows-mingw', 'windows-mingw', '4',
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
            with mock.patch.object(config, 'ROOT', root):
                k1 = toolchains.deps_cache_key()
                self.assertRegex(k1, r'^[0-9a-f]{12}$')
                deps.write_text('asio v2', encoding='utf-8')
                k2 = toolchains.deps_cache_key()
                self.assertNotEqual(k1, k2)
                json_cmake.write_text('json v2', encoding='utf-8')
                k3 = toolchains.deps_cache_key()
                self.assertNotEqual(k2, k3)
                yaml_cmake.write_text('rapidyaml v2', encoding='utf-8')
                k4 = toolchains.deps_cache_key()
                self.assertNotEqual(k3, k4)

            out_dir = root / 'out'
            stdout = Output()
            with mock.patch.object(config, 'ROOT', root), \
                    mock.patch.object(config, 'OUT', out_dir), \
                    mock.patch('sys.stdout', stdout):
                code = cli.main(['--deps-key'])
            self.assertEqual(code, 0)
            self.assertEqual(stdout.getvalue().strip(), k4)
            self.assertFalse((out_dir / 'summary.json').exists())

    def test_installer_and_deb_plans_propagate_ccache_env(self):
        with mock.patch.object(plans, 'plan_host_win'), \
                mock.patch.object(plans.shutil, 'which', return_value='C:/ISCC.exe'), \
                mock.patch.object(toolchains, 'find_ccache', return_value='C:/tools/ccache.exe'), \
                mock.patch.dict(os.environ, {'LOCALAPPDATA': 'C:/Users/u/AppData/Local', 'PATH': ''}, clear=True):
            inst_steps = plans.plan_installer('4')
        self.assertEqual(inst_steps[0].env['CMAKE_CXX_COMPILER_LAUNCHER'], 'C:/tools/ccache.exe')

        with mock.patch.object(config, 'WINDOWS', False), \
                mock.patch.object(toolchains, 'linux_probe', return_value=None), \
                mock.patch.object(toolchains, 'find_ccache', return_value='/usr/bin/ccache'), \
                mock.patch.dict(os.environ, {'HOME': '/home/u', 'PATH': '/usr/bin'}, clear=True):
            with mock.patch.dict(sys.modules, {'package_linux': mock.Mock(
                    os_release=mock.Mock(return_value=('ubuntu', '26.04')),
                    gui_supported=mock.Mock(return_value=True))}):
                deb_steps = plans.plan_deb('4')
        self.assertEqual(deb_steps[0].env['CMAKE_CXX_COMPILER_LAUNCHER'], '/usr/bin/ccache')

    def test_wsl_plans_use_per_worktree_src_symlink_and_basedir(self):
        probe = (['wsl.exe'], {'WSL_UTF8': '1'}, '/home/user', '/home/user/.cache/drivelink/wt-1234', '/usr/bin/ccache')
        with mock.patch.object(config, 'WINDOWS', True), \
                mock.patch.object(toolchains, 'linux_probe', return_value=probe), \
                mock.patch.dict(sys.modules, {'version': mock.Mock(full=mock.Mock(return_value='0.3.2'))}):
            host_steps = plans.plan_host_linux('4')
            agent_steps = plans.plan_agent('4')
            deb_steps = plans.plan_deb('4')
            ros_steps = plans.plan_ros('4')
        for steps in (host_steps, agent_steps, deb_steps, ros_steps):
            self.assertEqual(steps[0].env['CCACHE_BASEDIR'], '/home/user/.cache/drivelink/wt-1234')
            self.assertIn('CCACHE_BASEDIR', steps[0].env['WSLENV'].split(':'))
        self.assertIn('/home/user/.cache/drivelink/wt-1234/src/host/superbuild', host_steps[0].argv)
        self.assertIn('/home/user/.cache/drivelink/wt-1234/src/host/superbuild', agent_steps[0].argv)
        self.assertEqual(deb_steps[0].env['DRIVELINK_SOURCE_DIR'], '/home/user/.cache/drivelink/wt-1234/src')
        self.assertIn('/home/user/.cache/drivelink/wt-1234/src', ros_steps[0].argv)

    def test_wsl_cache_env_exports_shared_cache_paths(self):
        with mock.patch.object(config, 'ROOT', Path('C:/work/wt')):
            env = toolchains.wsl_cache_env({'WSLENV': 'EXISTING'}, '/home/user',
                                           basedir='/mnt/c/work/wt', ccache='/usr/bin/ccache')
        self.assertEqual(env['CCACHE_DIR'], '/home/user/.cache/drivelink/ccache')
        self.assertEqual(env['CCACHE_BASEDIR'], '/mnt/c/work/wt')
        self.assertEqual(env['CCACHE_NOHASHDIR'], '1')
        self.assertEqual(env['CCACHE_COMPILERCHECK'], 'content')
        self.assertEqual(env['CCACHE_MAXSIZE'], config.CCACHE_LOCAL_MAXSIZE)
        self.assertEqual(env['CMAKE_C_COMPILER_LAUNCHER'], '/usr/bin/ccache')
        self.assertEqual(env['CMAKE_CXX_COMPILER_LAUNCHER'], '/usr/bin/ccache')
        self.assertTrue(env['DRIVELINK_DEPS_CACHE'].startswith('/home/user/.cache/drivelink/deps-'))
        wsl_vars = env['WSLENV'].split(':')
        self.assertEqual(wsl_vars[0], 'EXISTING')
        for name in ('DRIVELINK_DEPS_CACHE', 'CMAKE_C_COMPILER_LAUNCHER', 'CMAKE_CXX_COMPILER_LAUNCHER',
                     'CCACHE_DIR', 'CCACHE_BASEDIR', 'CCACHE_NOHASHDIR', 'CCACHE_COMPILERCHECK', 'CCACHE_MAXSIZE'):
            self.assertIn(name, wsl_vars)

    def test_wsl_cache_env_ignores_windows_paths_and_handles_missing_ccache(self):
        env = toolchains.wsl_cache_env(
            {'CCACHE_DIR': r'C:\Users\u\AppData\Local\drivelink\ccache',
             'CCACHE_BASEDIR': r'C:\repo',
             'CMAKE_CXX_COMPILER_LAUNCHER': 'C:/Strawberry/c/bin/ccache.exe'},
            '/home/user', basedir='/mnt/c/repo', ccache='',
        )
        self.assertEqual(env['CCACHE_DISABLE'], '1')
        self.assertIn('CCACHE_DISABLE', env['WSLENV'].split(':'))
        self.assertIn('DRIVELINK_DEPS_CACHE', env['WSLENV'].split(':'))

        env_with_win_override = toolchains.wsl_cache_env(
            {'CCACHE_DIR': r'C:\win\ccache', 'CCACHE_BASEDIR': r'C:\repo',
             'CMAKE_CXX_COMPILER_LAUNCHER': 'C:/tools/ccache.exe'},
            '/home/user', basedir='/mnt/c/repo', ccache='/usr/bin/ccache',
        )
        self.assertEqual(env_with_win_override['CCACHE_DIR'], '/home/user/.cache/drivelink/ccache')
        self.assertEqual(env_with_win_override['CCACHE_BASEDIR'], '/mnt/c/repo')
        self.assertEqual(env_with_win_override['CMAKE_CXX_COMPILER_LAUNCHER'], '/usr/bin/ccache')

    def test_superbuild_cmakelists_guards_ccache_auto_find_with_not_win32(self):
        cmake = (config.ROOT / 'host' / 'superbuild' / 'CMakeLists.txt').read_text(encoding='utf-8')
        line = next(l for l in cmake.splitlines() if 'CMAKE_CXX_COMPILER_LAUNCHER' in l)
        self.assertIn('NOT WIN32', line)
