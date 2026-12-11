"""Toolchain discovery, environment setup, and cache wiring."""
import functools
import hashlib
import os
from pathlib import Path
import shutil
import subprocess
import sys

from . import config


def need(*tools, path=None):
    missing = [tool for tool in tools if not shutil.which(tool, path=path)]
    if missing:
        raise config.Unavailable('not on PATH: ' + ', '.join(missing))


def need_yaml():
    try:
        import yaml  # noqa: F401  (the generator needs it)
    except ImportError:
        raise config.Unavailable(f'PyYAML is missing for {sys.executable}') from None


def need_docker():
    need('docker')
    alive = subprocess.run(['docker', 'info', '--format', '{{.ServerVersion}}'],
                           capture_output=True, text=True, errors='replace')
    if alive.returncode != 0:
        raise config.Unavailable('Docker is not running: start Docker Desktop or the Docker daemon')


def parse_env(text, marker):
    """The NAME=VALUE lines after `marker`. Names are upper case, as os.environ has them."""
    env = {}
    for line in text.split(marker, 1)[1].splitlines():
        name, sep, value = line.partition('=')
        if sep and name:
            env[name.upper()] = value
    return env


@functools.cache
def idf_env():
    """The exported ESP-IDF environment: the caller's, or export.ps1's on Windows."""
    env = dict(os.environ)
    if env.get('IDF_PATH') and env.get('IDF_PYTHON_ENV_PATH'):
        env.setdefault('CCACHE_BASEDIR', str(config.ROOT))
        env.setdefault('CCACHE_NOHASHDIR', '1')
        return env  # exported already: CI, or an IDF shell
    if not config.WINDOWS:
        raise config.Unavailable('ESP-IDF is not exported (run `. $IDF_PATH/export.sh` first)')
    export = Path(env.get('IDF_PATH') or config.IDF_DEFAULT) / 'export.ps1'
    shell = shutil.which('pwsh') or shutil.which('powershell')
    if not export.is_file() or not shell:
        raise config.Unavailable(f'{export} or PowerShell not found (set IDF_PATH)')
    # The two fixes of firmware/CLAUDE.md ("Commands"): a tools path that has
    # the Python env, and Python 3.11 first on PATH.
    if not (Path(env.get('IDF_TOOLS_PATH', '')) / 'python_env').is_dir():
        env['IDF_TOOLS_PATH'] = str(Path.home() / '.espressif')
    if config.IDF_PYTHON_311.is_dir():
        env['PATH'] = f"{config.IDF_PYTHON_311};{env['PATH']}"
    env.pop('MSYSTEM', None)  # set by Git Bash; ESP-IDF refuses to run under MSYS
    marker = '---validate-env---'
    script = (f". '{export}' *> $null; '{marker}'; "
              "Get-ChildItem Env: | ForEach-Object { $_.Name + '=' + $_.Value }")
    done = subprocess.run([shell, '-NoProfile', '-NonInteractive', '-Command', script],
                          env=env, capture_output=True, text=True, errors='replace')
    exported = parse_env(done.stdout, marker) if marker in done.stdout else {}
    if not exported.get('IDF_PYTHON_ENV_PATH'):
        errors = [line for line in (done.stdout + done.stderr).splitlines() if line.startswith('ERROR')]
        raise config.Unavailable('ESP-IDF export failed' + (f' ({errors[0]})' if errors else '')
                                 + '; see firmware/CLAUDE.md ("Commands")')
    exported.setdefault('CCACHE_BASEDIR', str(config.ROOT))
    exported.setdefault('CCACHE_NOHASHDIR', '1')
    return exported


def windows_ccache_dir(env=None):
    src = os.environ if env is None else env
    local_app_data = src.get('LOCALAPPDATA', '')
    if not local_app_data:
        return None
    return Path(local_app_data) / 'drivelink' / 'tools' / f'ccache-{config.CCACHE_WIN_VERSION}'


def windows_ccache_exe(env=None):
    directory = windows_ccache_dir(env)
    return directory / 'ccache.exe' if directory is not None else None


def windows_arm_dir(env=None):
    src = os.environ if env is None else env
    local_app_data = src.get('LOCALAPPDATA', '')
    if not local_app_data:
        return None
    return Path(local_app_data) / 'drivelink' / 'tools' / f'arm-gnu-toolchain-{config.ARM_TOOLCHAIN_VERSION}'


def arm_toolchain_env():
    """Return environment with the pinned Arm GNU Toolchain (14.3.rel1 / GCC 14.3.1)."""
    env = dict(os.environ)
    if config.WINDOWS:
        arm_dir = windows_arm_dir(env)
        arm_bin = arm_dir / 'bin' if arm_dir is not None else None
        gcc = arm_bin / 'arm-none-eabi-gcc.exe' if arm_bin is not None else None
        cmake = config.QT_DIRS[1] / 'cmake.exe'
        ninja = config.QT_DIRS[2] / 'ninja.exe'
        if gcc is None or not gcc.is_file():
            raise config.Unavailable(
                f'Arm GNU Toolchain {config.ARM_TOOLCHAIN_VERSION} not found at {arm_bin}; '
                'run: python tools/setup_windows.py arm'
            )
        missing = [str(tool) for tool in (cmake, ninja) if not tool.is_file()]
        if missing:
            raise config.Unavailable('fw-h723 needs Qt CMake and Ninja; missing: ' + ', '.join(missing))
        prepend = [str(arm_bin), str(config.QT_DIRS[1]), str(config.QT_DIRS[2])]
        env['PATH'] = ';'.join([*prepend, env.get('PATH', '')])
        fix = 'run: python tools/setup_windows.py arm --force'
    else:
        need('cmake', 'ninja')
        arm_bin = Path(env.get('DRIVELINK_ARM_TOOLCHAIN_BIN') or f'{config.ARM_LINUX_PREFIX}/bin')
        gcc = arm_bin / 'arm-none-eabi-gcc'
        if not gcc.is_file():
            raise config.Unavailable(
                f'Arm GNU Toolchain {config.ARM_TOOLCHAIN_VERSION} not found at {arm_bin}; '
                'run: sudo sh tools/setup_linux.sh arm'
            )
        env['PATH'] = f"{arm_bin}:{env.get('PATH', '')}"
        fix = 'run: sudo sh tools/setup_linux.sh arm'
    try:
        version = subprocess.run([str(gcc), '-dumpfullversion'], env=env,
                                 capture_output=True, text=True, check=True).stdout.strip()
    except (OSError, subprocess.CalledProcessError) as error:
        raise config.Unavailable(f'cannot query Arm GCC {gcc}: {error}') from error
    if version != config.ARM_GCC_VERSION:
        raise config.Unavailable(
            f'fw-h723 requires Arm GCC {config.ARM_GCC_VERSION} ({config.ARM_TOOLCHAIN_VERSION}), '
            f'found {version!r} at {gcc}; {fix}'
        )
    return ccache_env(env)


def find_ccache(env=None, *, windows=None):
    """Find ccache for the host OS (Windows uses only the pinned tools dir)."""
    is_win = config.WINDOWS if windows is None else windows
    src = os.environ if env is None else env
    if src.get('CCACHE_DISABLE') == '1':
        return None
    if is_win:
        exe = windows_ccache_exe(src)
        return exe.as_posix() if exe is not None and exe.is_file() else None
    return shutil.which('ccache', path=src.get('PATH'))


def default_ccache_dir(env=None, *, windows=None):
    is_win = config.WINDOWS if windows is None else windows
    src = os.environ if env is None else env
    if is_win and src.get('LOCALAPPDATA'):
        return str(Path(src['LOCALAPPDATA']) / 'drivelink' / 'ccache')
    home = src.get('HOME') or (src.get('USERPROFILE') if is_win else None)
    if home:
        return (str(Path(home) / '.cache' / 'drivelink' / 'ccache')
                if is_win else f'{home.rstrip("/")}/.cache/drivelink/ccache')
    try:
        return str(Path.home() / '.cache' / 'drivelink' / 'ccache')
    except RuntimeError:
        return None


def ccache_env(env=None, *, basedir=None, cache_dir=None, windows=None):
    """Return a copy of env with ccache launcher and settings enabled when available."""
    is_win = config.WINDOWS if windows is None else windows
    merged = dict(os.environ if env is None else env)
    launcher = find_ccache(merged, windows=is_win)
    if not launcher:
        if is_win:
            # Prevent CMake's find_program fallback from picking up Strawberry's ccache on PATH.
            merged['CCACHE_DISABLE'] = '1'
        return merged
    merged.setdefault('CMAKE_C_COMPILER_LAUNCHER', launcher)
    merged.setdefault('CMAKE_CXX_COMPILER_LAUNCHER', launcher)
    resolved_dir = cache_dir or default_ccache_dir(merged, windows=is_win)
    if resolved_dir:
        merged.setdefault('CCACHE_DIR', resolved_dir)
    merged.setdefault('CCACHE_BASEDIR', str(basedir if basedir is not None else config.ROOT))
    merged.setdefault('CCACHE_NOHASHDIR', '1')
    merged.setdefault('CCACHE_COMPILERCHECK', 'content')
    merged.setdefault('CCACHE_MAXSIZE', config.CCACHE_LOCAL_MAXSIZE)
    return merged


def wsl_path(path):
    """Convert a Windows Path (or string) to its /mnt/<drive>/... WSL path."""
    posix = Path(path).as_posix()
    if len(posix) >= 2 and posix[1] == ':' and posix[0].isalpha():
        return f'/mnt/{posix[0].lower()}{posix[2:]}'
    return posix


def ctest_jobs(jobs, cap=4):
    """Cap CTest parallelism so offscreen Qt and vdev processes don't oversubscribe."""
    return str(max(1, min(cap, int(jobs))))


def deps_cache_key():
    """Short hash of pinned FetchContent specs so shared caches rotate on updates."""
    digest = hashlib.sha256()
    for rel in ('host/cmake/Dependencies.cmake', 'host/cmake/Json.cmake', 'host/cmake/Yaml.cmake'):
        file = config.ROOT / rel
        digest.update(file.read_bytes() if file.is_file() else b'missing')
    return digest.hexdigest()[:12]


def wsl_cache_env(env, home, basedir=None, ccache='ccache'):
    """Pass shared Linux ccache and FetchContent cache paths into WSL."""
    cache_root = f'{home}/.cache/drivelink'
    merged = dict(env or os.environ)

    def set_linux_var(name, value):
        existing = merged.get(name, '')
        if not existing.startswith('/'):
            merged[name] = value

    set_linux_var('DRIVELINK_DEPS_CACHE', f'{cache_root}/deps-{deps_cache_key()}')
    exports = ['DRIVELINK_DEPS_CACHE']
    if merged.get('CCACHE_DISABLE') != '1' and ccache:
        for var in ('CMAKE_C_COMPILER_LAUNCHER', 'CMAKE_CXX_COMPILER_LAUNCHER'):
            existing = merged.get(var, '')
            if not existing or (':' in existing or '\\' in existing):
                merged[var] = ccache
        set_linux_var('CCACHE_DIR', f'{cache_root}/ccache')
        set_linux_var('CCACHE_BASEDIR', basedir or wsl_path(config.ROOT))
        merged.setdefault('CCACHE_NOHASHDIR', '1')
        merged.setdefault('CCACHE_COMPILERCHECK', 'content')
        merged.setdefault('CCACHE_MAXSIZE', config.CCACHE_LOCAL_MAXSIZE)
        exports.extend((
            'CMAKE_C_COMPILER_LAUNCHER',
            'CMAKE_CXX_COMPILER_LAUNCHER',
            'CCACHE_DIR',
            'CCACHE_BASEDIR',
            'CCACHE_NOHASHDIR',
            'CCACHE_COMPILERCHECK',
            'CCACHE_MAXSIZE',
        ))
    else:
        merged['CCACHE_DISABLE'] = '1'
        exports.append('CCACHE_DISABLE')
    names = [item for item in merged.get('WSLENV', '').split(':') if item]
    for name in exports:
        if name not in names:
            names.append(name)
    merged['WSLENV'] = ':'.join(names)
    return merged


def linux_packages_hint(profile):
    what = {'agent': 'compilers, CMake, Ninja, ccache, Python 3',
            'base': 'compilers, CMake, Ninja, ccache, Python 3',
            'ros': 'ROS 2 Lyrical or Jazzy with ros2_control, colcon'}.get(
        profile, 'compilers, CMake, Ninja, ccache, Qt 6.10')
    return f'Linux {profile} packages missing ({what}); run: sudo sh tools/setup_linux.sh {profile}'


def linux_probe(profile='host'):
    """Native Linux: None. Windows: (wsl, env, $HOME, wt_cache, ccache) for WSL.

    Creates ~/.cache/drivelink/<worktree_key>/src -> <wsl checkout> so CMake
    and ccache see identical relative paths across different worktrees.
    `profile` is the tools/setup_linux.sh profile the check needs.
    """
    hint = linux_packages_hint(profile)
    if not config.WINDOWS:
        need('cmake', 'ninja', 'g++')
        probe = subprocess.run(['sh', str(config.ROOT / 'tools/setup_linux.sh'), '--check', profile],
                               capture_output=True, text=True, errors='replace')
        if probe.returncode != 0:
            raise config.Unavailable(hint)
        return None
    distro = os.environ.get('DRIVELINK_WSL_DISTRO')
    wsl = ['wsl.exe', *(['-d', distro] if distro else [])]
    env = dict(os.environ, WSL_UTF8='1')
    need('wsl.exe')
    wk = config.worktree_key()
    probe = subprocess.run(
        [*wsl, '--cd', str(config.ROOT), '--exec', 'sh', '-c',
         f'sh tools/setup_linux.sh --check {profile} >/dev/null && '
         f'wt="$HOME/.cache/drivelink/{wk}" && '
         'mkdir -p "$wt" && ln -sfn "$PWD" "$wt/src" && '
         'printf "%s\\n%s\\n%s\\n" "$HOME" "$wt" "$(command -v ccache || true)"'],
        env=env, capture_output=True, text=True, errors='replace')
    lines = probe.stdout.splitlines()
    home = lines[0].strip() if lines else ''
    wt_cache = lines[1].strip() if len(lines) > 1 else ''
    wsl_ccache = lines[2].strip() if len(lines) > 2 else ''
    if probe.returncode != 0 or not home.startswith('/') or not wt_cache.startswith('/'):
        raise config.Unavailable(f'WSL: {hint}')
    return wsl, env, home, wt_cache, wsl_ccache


def version_env(env):
    """env plus DRIVELINK_VERSION_FULL (passed through WSLENV): a Linux build of a
    Windows worktree cannot ask git for the version."""
    sys.path.insert(0, str(config.ROOT / 'tools'))
    import version
    env = dict(env or os.environ, DRIVELINK_VERSION_FULL=version.full())
    env['WSLENV'] = ':'.join(filter(None, [env.get('WSLENV'), 'DRIVELINK_VERSION_FULL', 'DRIVELINK_JOBS']))
    return env


def ros_deb_docker():
    need_docker()
    out = config.ROOT / 'build/ros-debs'
    out.mkdir(parents=True, exist_ok=True)
    return ['docker', 'run', '--rm', '-v', f'{config.ROOT}:/src:ro', '-w', '/src', '-v', f'{out}:/out']
