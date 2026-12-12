"""Step planners for every validation check."""
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys

from . import config, toolchains

NOLOG = ['-B', 'build_variant', '-D', 'SDKCONFIG=build_variant/sdkconfig',
         '-D', 'SDKCONFIG_DEFAULTS=sdkconfig.defaults;sdkconfig.ci.nolog']

# The S3 aux target's two board files, each in its own build directory under
# aux_controller/targets/esp32s3/build/.
AUX_S3_SPI = ['-B', 'build/spi', '-D', 'SDKCONFIG=build/spi/sdkconfig', '-D', 'SDKCONFIG_DEFAULTS=sdkconfig.defaults']
AUX_S3_I2C = ['-B', 'build/i2c', '-D', 'SDKCONFIG=build/i2c/sdkconfig',
              '-D', 'SDKCONFIG_DEFAULTS=sdkconfig.defaults;sdkconfig.board_i2c']

ROS_PHASES = [
    ('superbuild (agent, vdev, cli)', 'superbuild', 'build'),
    ('colcon build', 'build', 'build'),
    ('colcon test', 'test', 'test'),
]


def idf_build(cwd, *options):
    def plan(jobs):
        env = toolchains.idf_env()
        idf_py = str(Path(env['IDF_PATH']) / 'tools' / 'idf.py')
        # idf.py has no job option for Ninja; the scheduler limits concurrent builds.
        return [config.Step('idf.py build', ['python', idf_py, *options, 'build'],
                            cwd=config.ROOT / cwd, env=env, warning_free=True, kind='build')]
    return plan


def fw_version_matches():
    """True when the S3 build already configured this checkout's exact version."""
    if config.CI:
        return False
    desc = config.ROOT / config.FW_S3 / 'build/project_description.json'
    if not desc.is_file():
        return False
    try:
        built = json.loads(desc.read_text(encoding='utf-8')).get('project_version')
    except (OSError, ValueError):
        return False
    sys.path.insert(0, str(config.ROOT / 'tools'))
    import version
    return built == version.full()


def plan_fw_package(jobs):
    """Reconfigure when the cached version differs (or in CI), build, package."""
    options = () if fw_version_matches() else ('reconfigure',)
    build = idf_build(config.FW_S3, *options)(jobs)
    return [*build, config.Step('package', ['python', 'tools/package_fw.py'], env=build[0].env, kind='build')]


def plan_hil_unit(_jobs):
    py = config.python()
    return [
        config.Step('bench library unit tests', [py, '-m', 'unittest', 'discover', '-s', 'bench/tests', '-t', '.'],
                    config.ROOT / 'host/test'),
        config.Step('HIL harness unit tests',
                    [py, '-m', 'pytest', '-c', 'host/test/hil/pytest.ini', 'host/test/hil/tests']),
        config.Step('HIL runner tests', [py, '-m', 'unittest', 'discover', '-s', 'tools/tests/hil']),
        config.Step('Bench firmware tool tests', [py, '-m', 'unittest', 'discover', '-s', 'tools/tests', '-p', 'test_bench_fw.py']),
        config.Step('WSL lending tests', [py, '-m', 'unittest', 'discover', '-s', 'tools/tests', '-p', 'test_wsl_serial.py']),
    ]


def plan_gen(jobs):
    toolchains.need_yaml()
    py = config.python()
    return [
        config.Step('generated files are current', [py, 'tools/gen/gen.py', '--check']),
        config.Step('vendor manifest is valid', [py, 'tools/vendor.py', '--check']),
        config.Step('hwcaps generated files are current', [py, 'tools/hwcaps/gen.py', '--check']),
        config.Step('versions match VERSION', [py, 'tools/version.py', '--check']),
        config.Step('generator tests', [py, '-m', 'unittest', 'discover', '-s', 'tools/gen/tests']),
        config.Step('hwcaps generator tests', [py, '-m', 'unittest', 'discover', '-s', 'tools/hwcaps/tests']),
        config.Step('validate.py tests', [py, '-m', 'unittest', 'discover', '-s', 'tools/tests']),
        config.Step('Python frame reference', [py, 'firmware/test/uart_comm/protocol.py']),
        config.Step('GUI Theme is current', [py, 'host/gui/theme/gen_theme.py', '--check']),
        config.Step('GUI Theme generator tests', [py, '-m', 'unittest', 'discover',
                                                  '-s', 'host/gui/theme', '-p', 'test_*.py']),
        config.Step('third-party notices are current', [py, 'host/gui/notices/gen_notices.py', '--check']),
        config.Step('firmware notices are current', [py, 'host/gui/notices/gen_notices.py', '--check',
                                                     '--manifest', f'{config.FW_S3}/notices/notices.json',
                                                     '--output', f'{config.FW_S3}/notices/THIRD_PARTY_NOTICES.txt']),
        config.Step('H723 firmware notices are current', [py, 'host/gui/notices/gen_notices.py', '--check',
                                                          '--manifest', f'{config.FW_H723}/notices/notices.json',
                                                          '--output', f'{config.FW_H723}/notices/THIRD_PARTY_NOTICES.txt']),
        config.Step('CLI and agent package notices are current', [py, 'host/gui/notices/gen_notices.py', '--check',
                                                                  '--manifest', 'host/notices/notices.json',
                                                                  '--output', 'host/notices/THIRD_PARTY_NOTICES.txt']),
        config.Step('notices generator tests', [py, '-m', 'unittest', 'discover',
                                                '-s', 'host/gui/notices', '-p', 'test_*.py']),
    ]


def plan_native(jobs):
    toolchains.need_yaml()
    # The generator fixtures run Python at build time.
    return cmake_native_steps('firmware/test/native', jobs, [f'-DPython3_EXECUTABLE={config.python()}'])


def plan_aux_native(jobs):
    return cmake_native_steps('aux_controller/test/native', jobs, [])


def cmake_native_steps(source, jobs, extra):
    """Configure, build and test a native CMake test project with the native
    compilers (UCRT64 GCC on Windows)."""
    build = f'{source}/build'
    cmake, ctest = 'cmake', 'ctest'
    options = []
    if config.WINDOWS:
        # Name every tool so Strawberry (or Qt's MinGW) cannot win via PATH.
        cmake = (config.QT_DIRS[1] / 'cmake.exe').as_posix()
        ctest = (config.QT_DIRS[1] / 'ctest.exe').as_posix()
        ninja = (config.QT_DIRS[2] / 'ninja.exe').as_posix()
        cc, cxx = [(config.UCRT_BIN / name).as_posix() for name in ('gcc.exe', 'g++.exe')]
        missing = [tool for tool in (cmake, ctest, ninja, cc, cxx) if not Path(tool).is_file()]
        if missing:
            raise config.Unavailable('native tests need MSYS2 UCRT64 GCC 16.2 and Qt CMake/Ninja; '
                                     'missing: ' + ', '.join(missing))
        env = dict(os.environ)
        env['PATH'] = ';'.join([str(config.UCRT_BIN), *map(str, config.QT_DIRS[1:]), env['PATH']])
        env = toolchains.ccache_env(env)
        build += '/ucrt64'  # never reuse a Strawberry CMake cache or object
        options = [f'-DCMAKE_C_COMPILER={cc}', f'-DCMAKE_CXX_COMPILER={cxx}',
                   f'-DCMAKE_MAKE_PROGRAM={ninja}']
    else:
        toolchains.need('cmake', 'ctest', 'ninja', 'gcc', 'g++')
        env = toolchains.ccache_env()
    return [
        config.Step('configure', [cmake, '-S', source, '-B', build, '-G', 'Ninja',
                                  *extra, *options], env=env, kind='build'),
        config.Step('build', [cmake, '--build', build, '--parallel', jobs], env=env, kind='build'),
        config.Step('test', [ctest, '--test-dir', build, '--output-on-failure'], env=env, kind='test'),
    ]


def plan_host(preset, configure_preset, jobs, env=None, ctest_cap=4):
    superbuild = config.ROOT / 'host/superbuild'
    configure = ['cmake', '--preset', configure_preset]
    deps = (env if env is not None else os.environ).get('DRIVELINK_DEPS_CACHE')
    if deps:
        deps_arg = deps.replace('\\', '/') if config.WINDOWS else deps
        configure.append(f'-DFETCHCONTENT_BASE_DIR={deps_arg}')
    return [
        config.Step('configure', configure, superbuild, env, kind='build'),
        config.Step('build', ['cmake', '--build', '--preset', preset, '--parallel', jobs], superbuild, env, kind='build'),
        config.Step('test', ['ctest', '--preset', preset, '--parallel', toolchains.ctest_jobs(jobs, cap=ctest_cap),
                             '-E', '^host-integration$'],
                    superbuild, env, kind='test'),
        config.Step('integration (verbose)', ['ctest', '--preset', preset, '-V', '-R', '^host-integration$',
                                              '--no-tests=error'], superbuild, env, kind='test'),
        config.Step('installed packages', [config.python(), 'host/test/install_smoke.py', '--build',
                                           f'host/superbuild/build/{preset}'], config.ROOT, env, kind='test'),
    ]


def plan_host_win(jobs):
    missing = [str(d) for d in config.QT_DIRS if not d.is_dir()]
    if missing:
        raise config.Unavailable('Qt tools not found: ' + ', '.join(missing))
    env = dict(os.environ)
    env['PATH'] = ';'.join([*map(str, config.QT_DIRS), env['PATH']])
    # Fail explicitly if the selected directory contains another compiler;
    # neither runner PATH defaults nor another MinGW kit enforce our floor.
    compiler = config.QT_DIRS[0] / 'g++.exe'
    try:
        version = subprocess.run([str(compiler), '-dumpfullversion'], env=env,
                                 capture_output=True, text=True, check=True).stdout.strip()
    except (OSError, subprocess.CalledProcessError) as error:
        raise config.Unavailable(f'cannot query Qt MinGW compiler {compiler}: {error}') from error
    if version != '13.1.0':
        raise config.Unavailable(f'host-win requires Qt MinGW GCC 13.1.0, found {version!r}')
    env = toolchains.ccache_env(env)
    # Concurrent vdev suites can miss request deadlines on Windows runners.
    return plan_host('windows-mingw', 'windows-mingw', jobs, env, ctest_cap=1)


def plan_installer(jobs):
    """The Release staging directory, its self-contained smoke and the installer."""
    plan_host_win(jobs)  # the same Qt MinGW 13.1 prerequisites
    iscc = shutil.which('ISCC') or next((str(d / 'ISCC.exe') for d in config.ISCC_DIRS if (d / 'ISCC.exe').is_file()), None)
    if not iscc:
        raise config.Unavailable('Inno Setup 6 not found; run: winget install --id JRSoftware.InnoSetup -e')
    env = dict(os.environ)
    env['PATH'] = ';'.join([*map(str, config.QT_DIRS), env['PATH']])
    env = toolchains.ccache_env(env)
    py = config.python()
    return [
        config.Step('build and stage', [py, 'tools/package_win.py', '--jobs', jobs, '--no-smoke', '--no-installer'],
                    env=env, kind='build'),
        config.Step('staged smoke', [py, 'tools/package_win.py', '--smoke-only'],
                    env=env, kind='test'),
        config.Step('Inno Setup installer', [py, 'tools/package_win.py', '--installer-only', '--iscc', iscc],
                    env=env, kind='build'),
    ]


def plan_host_linux(jobs):
    probe = toolchains.linux_probe()
    if probe is None:
        return plan_host('linux', 'linux', jobs, env=toolchains.ccache_env())
    # From Windows the Linux build runs in WSL. Both the `src` symlink and the
    # build dir live under ~/.cache/drivelink/<worktree_key>/ (Linux fs, outside
    # /tmp), so CCACHE_BASEDIR shares hits across worktrees with no rename locks.
    wsl, env, home, wt_cache, wsl_ccache = probe
    env = toolchains.wsl_cache_env(env, home, basedir=wt_cache, ccache=wsl_ccache)
    src = f'{wt_cache}/src'
    build = f'{wt_cache}/host-linux'
    deps = env['DRIVELINK_DEPS_CACHE']

    def inside(title, cwd, *command, kind='test'):
        return config.Step(title, [*wsl, '--cd', str(cwd), '--exec', *command], env=env, kind=kind)
    superbuild = config.ROOT / 'host/superbuild'
    return [
        inside('configure', superbuild, 'cmake', '--preset', 'linux', '-S', f'{src}/host/superbuild',
               '-B', build, f'-DFETCHCONTENT_BASE_DIR={deps}', kind='build'),
        inside('build', superbuild, 'cmake', '--build', build, '--parallel', jobs, kind='build'),
        inside('test', superbuild, 'ctest', '--test-dir', build, '--output-on-failure',
               '--parallel', toolchains.ctest_jobs(jobs), '-E', '^host-integration$', '-LE', 'agent', kind='test'),
        inside('integration (verbose)', superbuild, 'ctest', '--test-dir', build, '-V',
               '-R', '^host-integration$', '--no-tests=error', kind='test'),
        inside('installed packages', config.ROOT, 'python3', 'host/test/install_smoke.py', '--build', build, kind='test'),
    ]


def plan_agent(jobs):
    """drivelink-agent: the GUI-less superbuild, then the tests labelled `agent`."""
    probe = toolchains.linux_probe('agent')
    superbuild = config.ROOT / 'host/superbuild'
    test = ['ctest', '--output-on-failure', '-L', 'agent', '--no-tests=error']
    if probe is None:
        env = toolchains.ccache_env()
        build = superbuild / 'build/linux-no-gui'
        configure = ['cmake', '--preset', 'linux-no-gui']
        deps = env.get('DRIVELINK_DEPS_CACHE')
        if deps:
            configure.append(f'-DFETCHCONTENT_BASE_DIR={deps}')
        return [
            config.Step('configure', configure, superbuild, env, kind='build'),
            config.Step('build', ['cmake', '--build', str(build), '--parallel', jobs], superbuild, env, kind='build'),
            config.Step('test', [*test[:1], '--test-dir', str(build), *test[1:]], superbuild, env, kind='test'),
        ]
    # As host-linux: the WSL build directory is on the Linux filesystem.
    wsl, env, home, wt_cache, wsl_ccache = probe
    env = toolchains.wsl_cache_env(env, home, basedir=wt_cache, ccache=wsl_ccache)
    src = f'{wt_cache}/src'
    build = f'{wt_cache}/agent'
    deps = env['DRIVELINK_DEPS_CACHE']

    def inside(title, *command, kind='test'):
        return config.Step(title, [*wsl, '--cd', str(superbuild), '--exec', *command], env=env, kind=kind)
    return [
        inside('configure', 'cmake', '--preset', 'linux-no-gui', '-S', f'{src}/host/superbuild',
               '-B', build, f'-DFETCHCONTENT_BASE_DIR={deps}', kind='build'),
        inside('build', 'cmake', '--build', build, '--parallel', jobs, kind='build'),
        inside('test', *test[:1], '--test-dir', build, *test[1:], kind='test'),
    ]


def plan_deb(jobs):
    """The Linux release build, its staged smoke and the .deb packages (build/deb/):
    drivelink-cli and drivelink-agent, and the GUI's drivelink where Ubuntu's Qt
    meets its floor (26.04, the WSL distro; not 24.04)."""
    profile = 'host'
    if not config.WINDOWS:
        sys.path.insert(0, str(config.ROOT / 'tools'))
        import package_linux
        profile = 'host' if package_linux.gui_supported(*package_linux.os_release()) else 'agent'
    probe = toolchains.linux_probe(profile)
    if probe is None:
        base = ['python3', 'tools/package_linux.py']
        env = toolchains.ccache_env()
    else:
        # WSL's git cannot read a Windows worktree: pass this checkout's version.
        # The stage needs a Linux filesystem (dpkg-deb checks file modes).
        wsl, env, home, wt_cache, wsl_ccache = probe
        env = toolchains.wsl_cache_env(env, home, basedir=wt_cache, ccache=wsl_ccache)
        sys.path.insert(0, str(config.ROOT / 'tools'))
        import version
        env = dict(env, DRIVELINK_VERSION_FULL=version.full(),
                   DRIVELINK_SOURCE_DIR=f'{wt_cache}/src',
                   WSLENV=':'.join(filter(None, [env.get('WSLENV'), 'DRIVELINK_VERSION_FULL', 'DRIVELINK_SOURCE_DIR'])))
        build = f'{wt_cache}/linux-release'
        base = [*wsl, '--cd', str(config.ROOT), '--exec', 'python3', 'tools/package_linux.py', '--build-dir', build]
    return [
        config.Step('build and stage', [*base, '--jobs', jobs, '--stage-only'], env=env, kind='build'),
        config.Step('staged smoke', [*base, '--smoke-only'], env=env, kind='test'),
        config.Step('create .deb packages', [*base, '--pack-only'], env=env, kind='build'),
    ]


def plan_apt_repo(jobs):
    """The H3d apt repository built from the `deb` check's packages (build/deb, or
    DRIVELINK_APT_DEBS: CI passes every release's) with a throwaway key, then
    checked by apt itself: signature, indices, resolution, and that another key,
    no signature or a changed index is refused."""
    probe = toolchains.linux_probe('base')
    debs = os.environ.get('DRIVELINK_APT_DEBS') or 'build/deb'
    if probe is None:
        toolchains.need('gpg', 'dpkg-deb', 'apt-get')
        out = (config.ROOT / 'build/apt').as_posix()
        wrap, env = [], None
    else:
        # The repository is written on the Linux filesystem (pool copies, file modes).
        wsl, env, home, wt_cache, _ = probe
        out = f'{wt_cache}/apt-repo'
        wrap = [*wsl, '--cd', str(config.ROOT), '--exec']
    key = f'{out}-key.asc'
    tool = [*wrap, 'python3', 'tools/apt_repo.py']
    complete = []
    if config.CI:
        arches = os.environ.get('DRIVELINK_APT_ARCHES', '').strip()
        complete = ['--complete', *arches.split()] if arches else ['--complete']
    return [
        config.Step('build (throwaway key)', [*tool, 'build', '--debs', debs, '--out', out, '--clean',
                                              '--throwaway-key', '--public-key-out', key, *complete], env=env, kind='build'),
        config.Step('verify with apt', [*tool, 'verify', '--repo', out, '--key', key], env=env, kind='test'),
    ]


def plan_ros(jobs):
    """drivelink_hardware (H4a): the agent, vdev and CLI from the superbuild, then
    colcon build and test of protocol/, host/libdrivelink and host/ros against
    the installed ROS 2 (Lyrical in WSL; the ROS image's distribution in CI)."""
    probe = toolchains.linux_probe('ros')
    if probe is None:
        build, wrap, env = (config.ROOT / 'build/ros').as_posix(), [], toolchains.ccache_env()
        argv_prefix = [*wrap, 'sh', 'tools/ros_check.sh']
    else:
        wsl, env, home, wt_cache, wsl_ccache = probe
        env = toolchains.wsl_cache_env(env, home, basedir=wt_cache, ccache=wsl_ccache)
        build = f'{wt_cache}/ros'
        src = f'{wt_cache}/src'
        argv_prefix = [*wsl, '--exec', 'sh', '-c',
                       'cd "$1" && shift && exec sh tools/ros_check.sh "$@"', '--', src]
    env = dict(toolchains.version_env(env), DRIVELINK_JOBS=jobs)
    return [config.Step(title, [*argv_prefix, phase, build], env=env, warning_free=True, kind=kind)
            for title, phase, kind in ROS_PHASES]


def plan_ros_jazzy(jobs):
    """Run the source checks in Docker with a read-only checkout and a build volume."""
    toolchains.need_docker()
    image = 'drivelink-ros:jazzy'
    env = dict(toolchains.version_env(None), DRIVELINK_JOBS=jobs)
    deps = f'/cache/deps-{toolchains.deps_cache_key()}'
    run = ['docker', 'run', '--rm', '-v', f'{config.ROOT}:/src:ro', '-w', '/src',
           '-v', 'drivelink-ros-jazzy:/cache', '-e', 'DRIVELINK_VERSION_FULL', '-e', 'DRIVELINK_JOBS',
           '-e', 'CCACHE_DIR=/cache/ccache', '-e', 'CCACHE_BASEDIR=/src', '-e', 'CCACHE_NOHASHDIR=1',
           '-e', f'DRIVELINK_DEPS_CACHE={deps}', image]
    build = f'/cache/{config.worktree_key()}'
    return [config.Step('image (ros:jazzy + setup_linux.sh ros)',
                        ['docker', 'build', '-q', '-t', image, '--build-arg', 'DISTRO=jazzy',
                         '-f', str(config.ROOT / 'tools/ros.Dockerfile'), str(config.ROOT / 'tools')], env=env, kind='build'),
            *(config.Step(title, [*run, 'sh', 'tools/ros_check.sh', phase, build], env=env, warning_free=True, kind=kind)
              for title, phase, kind in ROS_PHASES)]


def plan_ros_deb(jobs):
    package = ['python3', 'tools/package_ros.py', '--jobs', jobs]
    if config.CI:
        return [config.Step('Bloom build', package, warning_free=True, kind='build')]
    run = [*toolchains.ros_deb_docker(), '-v', 'drivelink-ros-deb-cache:/cache',
           '-e', 'CCACHE_DIR=/cache/ccache', '-e', 'DRIVELINK_DEPS_CACHE=/cache/deps']
    env = toolchains.version_env(None)
    steps = []
    for distro in ('jazzy', 'lyrical'):
        image = f'drivelink-ros-deb:{distro}'
        steps.extend((
            config.Step(f'{distro} package build image',
                        ['docker', 'build', '-q', '-t', image, '--build-arg', f'DISTRO={distro}',
                         '--build-arg', 'PROFILE=ros-deb', '-f', str(config.ROOT / 'tools/ros.Dockerfile'),
                         str(config.ROOT / 'tools')], kind='build'),
            config.Step(f'{distro} Bloom build', [*run, '-e', 'DRIVELINK_VERSION_FULL', image,
                                                  *package, '--out', f'/out/{distro}'],
                        env=env, warning_free=True, kind='build'),
        ))
    return steps


def plan_ros_deb_install(jobs):
    smoke = ['python3', 'host/test/apt_repo_smoke.py', '--ros']
    if config.CI:
        return [config.Step('signed apt install and launch', [*smoke, '--repo', 'apt-repo/apt',
                                                             '--key', 'apt-repo/apt-key.asc'], kind='test')]
    run = toolchains.ros_deb_docker()
    smoke += ['--repo', '/out/apt', '--key', '/out/apt-key.asc']
    image = 'drivelink-ros-deb:jazzy'
    deps = f'/cache/deps-{toolchains.deps_cache_key()}'
    pkg_cmd = [*run, '-e', 'DRIVELINK_VERSION_FULL', '-v', 'drivelink-ros-jazzy:/cache',
               '-e', 'CCACHE_DIR=/cache/ccache', '-e', 'CCACHE_BASEDIR=/src', '-e', 'CCACHE_NOHASHDIR=1',
               '-e', f'DRIVELINK_DEPS_CACHE={deps}', image,
               'python3', 'tools/package_linux.py', '--out', '/out/linux-jazzy',
               '--build-dir', f'/cache/{config.worktree_key()}/linux-release']
    pkg_env = toolchains.version_env(None)
    return [
        config.Step('Ubuntu 24.04 agent and CLI build and stage', [*pkg_cmd, '--jobs', jobs, '--stage-only'],
                    env=pkg_env, kind='build'),
        config.Step('Ubuntu 24.04 agent and CLI staged smoke', [*pkg_cmd, '--smoke-only'],
                    env=pkg_env, kind='test'),
        config.Step('Ubuntu 24.04 agent and CLI .deb packages', [*pkg_cmd, '--pack-only'],
                    env=pkg_env, kind='build'),
        config.Step('sign the two suites (throwaway key)',
                    [*run, image, 'python3', 'tools/apt_repo.py', 'build', '--debs', 'build/deb',
                     '--debs', '/out/linux-jazzy', '--debs', '/out/jazzy', '--debs', '/out/lyrical',
                     '--out', '/out/apt', '--clean', '--throwaway-key', '--public-key-out', '/out/apt-key.asc'],
                    kind='build'),
        *(config.Step(f'{distro} signed apt install and launch',
                      [*run, '-v', f'drivelink-apt-cache-{distro}:/var/cache/apt/archives', f'ros:{distro}',
                       'sh', '-c', 'rm -f /etc/apt/apt.conf.d/docker-clean && exec "$@"', '--', *smoke],
                      kind='test')
          for distro in ('jazzy', 'lyrical')),
    ]


def plan_guide(jobs):
    toolchains.need_yaml()
    toolchains.need('node', 'npm')
    if not (config.ROOT / 'guide/node_modules').is_dir():
        raise config.Unavailable('guide npm dependencies missing; run: npm --prefix guide ci')
    py = config.python()
    return [
        config.Step('guide unit tests', [py, '-m', 'unittest', 'discover', '-s', 'guide/tests'], kind='test'),
        config.Step('build Astro guide and search', [py, 'tools/guide.py', 'build'], warning_free=True, kind='build'),
        config.Step('check the built guide', [py, 'tools/guide.py', 'check'], kind='test'),
    ]


def plan_aux_s3(jobs):
    app = 'aux_controller/targets/esp32s3'
    return idf_build(app, *AUX_S3_SPI)(jobs) + idf_build(app, *AUX_S3_I2C)(jobs)


def plan_fw_h723(jobs):
    env = toolchains.arm_toolchain_env()
    cmake = (config.QT_DIRS[1] / 'cmake.exe').as_posix() if config.WINDOWS else 'cmake'
    build = f'{config.FW_H723}/build'
    toolchain = (config.ROOT / 'firmware/platforms/stm32/cmake/arm-none-eabi.cmake').as_posix()
    configure = [cmake, '-S', config.FW_H723, '-B', build, '-G', 'Ninja',
                 f'-DCMAKE_TOOLCHAIN_FILE={toolchain}']
    if config.WINDOWS:
        configure.append(f'-DCMAKE_MAKE_PROGRAM={(config.QT_DIRS[2] / "ninja.exe").as_posix()}')
    return [
        config.Step('configure', configure, env=env, warning_free=True, kind='build'),
        config.Step('build', [cmake, '--build', build, '--parallel', jobs],
                    env=env, warning_free=True, kind='build'),
    ]
