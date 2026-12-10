#!/usr/bin/env python3
"""Run DriveLink's validation checks: one list, used locally and by CI.

    python tools/validate.py quick          # generator, native and aux native tests, this OS's host tests (+ agent on Linux)
    python tools/validate.py full           # every check below (docs/development.md says when)
    python tools/validate.py --only fw-nolog
    python tools/validate.py --list
    python tools/validate.py --affected origin/main   # CI job and matrix filter for PRs

Locally, checks default to `--concurrency builds`: independent build steps
overlap (up to `--max-builds`), while test steps never overlap; `--concurrency serial`
runs one check at a time (the default in CI), and `--concurrency full` overlaps
tests too. Each check sets up its own toolchain. Logs and the summary go to
build/validate/. Passed checks are shared across worktrees in
$(git rev-parse --git-common-dir)/drivelink-validate/passes.json, while
per-worktree state stays in build/validate/state.json (--force runs anyway).

No check flashes a board or opens a serial port. Hardware tests stay separate
(firmware/CLAUDE.md, "Hardware-in-the-loop and smoke tests").

Standard library only. The guide is in docs/development.md ("Validation").
"""
import argparse
import base64
import contextlib
import dataclasses
import datetime
import functools
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import threading
import time
import urllib.error
import urllib.request

ROOT = Path(__file__).resolve().parents[1]
FW_S3 = 'firmware/targets/esp32s3'
OUT = ROOT / 'build' / 'validate'  # ignored by .gitignore (build/)
WINDOWS = os.name == 'nt'
CI = bool(os.environ.get('CI') or os.environ.get('GITHUB_ACTIONS'))
GROUPS = bool(os.environ.get('GITHUB_ACTIONS'))
SHARED_PASSES_DIR = 'drivelink-validate'
SHARED_PASSES_FILE = 'passes.json'
SHARED_PASSES_LOCK = 'passes.lock'
SHARED_PASSES_MAX_PER_CHECK = 64
STEP_KINDS = ('build', 'test')
CONCURRENCY_LEVELS = ('serial', 'builds', 'full')
DEFAULT_MAX_BUILDS = 2
_SHARED_PASSES_THREAD_LOCK = threading.Lock()
_WORKTREE_STATE_LOCK = threading.RLock()
_REPORT_LOCK = threading.Lock()
_CONSOLE_LOCK = threading.Lock()
_STEP_RUN_CONTEXT = threading.local()

# This machine's toolchains, documented in docs/development.md and host/README.md.
# The windows-mingw preset and install_smoke.py name the same Qt compiler.
QT_TOOLS = Path('C:/Qt/Tools')
QT_DIRS = [QT_TOOLS / 'mingw1310_64/bin', QT_TOOLS / 'CMake_64/bin', QT_TOOLS / 'Ninja']
UCRT_BIN = Path('C:/msys64/ucrt64/bin')  # MSYS2 UCRT64 GCC 16.2; native tests only
IDF_DEFAULT = Path.home() / 'esp/v5.5.2/esp-idf'
IDF_PYTHON_311 = Path('C:/Espressif/tools/idf-python/3.11.2')

# Pinned Windows ccache release (never taken from PATH / Strawberry).
CCACHE_WIN_VERSION = '4.14.4'
CCACHE_WIN_SHA256 = 'e3084bd3660319dd27d561edb95e33a926b11ca1617985ea50ed8a2ec24fe80e'
CCACHE_WIN_URL = (
    f'https://github.com/ccache/ccache/releases/download/'
    f'v{CCACHE_WIN_VERSION}/ccache-{CCACHE_WIN_VERSION}-windows-x86_64.zip'
)
CCACHE_LOCAL_MAXSIZE = '5G'

# Paths that no check reads, and paths that only `gen` reads.
NOT_CODE = ['plans', '.claude', '.agents', '.github']
DOCS = [':(exclude)docs', ':(exclude,glob)**/*.md']


class Unavailable(Exception):
    """A prerequisite of the check is missing on this machine."""


class GhcrError(Exception):
    """Querying GHCR for prebuilt CI image metadata failed."""


class Failed(Exception):
    def __init__(self, message, detail='', warned=False):
        super().__init__(message)
        self.detail = detail
        self.warned = warned


@dataclasses.dataclass
class Step:
    title: str
    argv: list
    cwd: Path = ROOT
    env: dict = None
    warning_free: bool = False  # fail on any "warning:" in the output, like CI
    kind: str = 'test'          # 'build' or 'test'; default 'test' is the safe choice

    def __post_init__(self):
        if self.kind not in STEP_KINDS:
            raise ValueError(f'invalid step kind: {self.kind!r}')


@dataclasses.dataclass
class Check:
    name: str
    about: str
    plan: object                 # (jobs) -> [Step]; raises Unavailable
    windows_only: bool = False
    reads_docs: bool = False
    build_dir: Path = None       # removed before a run that follows a warning
    inputs: tuple = None         # git pathspecs this check reads (None = whole repo)
    after: tuple = ()            # check names that must finish before this check starts
    locks: tuple = ()            # shared directory/cache lock names held while running
    artifacts_dir: str = None    # repo-relative output directory consumed by downstream checks
    artifacts_glob: str = '**/*.deb'


def default_concurrency():
    return 'serial' if CI else 'builds'


# --- Toolchains ------------------------------------------------------------

def need(*tools, path=None):
    missing = [tool for tool in tools if not shutil.which(tool, path=path)]
    if missing:
        raise Unavailable('not on PATH: ' + ', '.join(missing))


def need_yaml():
    try:
        import yaml  # noqa: F401  (the generator needs it)
    except ImportError:
        raise Unavailable(f'PyYAML is missing for {sys.executable}') from None


def python():
    return Path(sys.executable).as_posix()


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
        env.setdefault('CCACHE_BASEDIR', str(ROOT))
        env.setdefault('CCACHE_NOHASHDIR', '1')
        return env  # exported already: CI, or an IDF shell
    if not WINDOWS:
        raise Unavailable('ESP-IDF is not exported (run `. $IDF_PATH/export.sh` first)')
    export = Path(env.get('IDF_PATH') or IDF_DEFAULT) / 'export.ps1'
    shell = shutil.which('pwsh') or shutil.which('powershell')
    if not export.is_file() or not shell:
        raise Unavailable(f'{export} or PowerShell not found (set IDF_PATH)')
    # The two fixes of firmware/CLAUDE.md ("Commands"): a tools path that has
    # the Python env, and Python 3.11 first on PATH.
    if not (Path(env.get('IDF_TOOLS_PATH', '')) / 'python_env').is_dir():
        env['IDF_TOOLS_PATH'] = str(Path.home() / '.espressif')
    if IDF_PYTHON_311.is_dir():
        env['PATH'] = f"{IDF_PYTHON_311};{env['PATH']}"
    env.pop('MSYSTEM', None)  # set by Git Bash; ESP-IDF refuses to run under MSYS
    marker = '---validate-env---'
    script = (f". '{export}' *> $null; '{marker}'; "
              "Get-ChildItem Env: | ForEach-Object { $_.Name + '=' + $_.Value }")
    done = subprocess.run([shell, '-NoProfile', '-NonInteractive', '-Command', script],
                          env=env, capture_output=True, text=True, errors='replace')
    exported = parse_env(done.stdout, marker) if marker in done.stdout else {}
    if not exported.get('IDF_PYTHON_ENV_PATH'):
        errors = [line for line in (done.stdout + done.stderr).splitlines() if line.startswith('ERROR')]
        raise Unavailable('ESP-IDF export failed' + (f' ({errors[0]})' if errors else '')
                          + '; see firmware/CLAUDE.md ("Commands")')
    exported.setdefault('CCACHE_BASEDIR', str(ROOT))
    exported.setdefault('CCACHE_NOHASHDIR', '1')
    return exported


def idf_build(cwd, *options):
    def plan(jobs):
        env = idf_env()
        idf_py = str(Path(env['IDF_PATH']) / 'tools' / 'idf.py')
        # idf.py has no job option for Ninja; the scheduler limits concurrent builds.
        return [Step('idf.py build', ['python', idf_py, *options, 'build'],
                     cwd=ROOT / cwd, env=env, warning_free=True, kind='build')]
    return plan


def fw_version_matches():
    """True when the S3 build already configured this checkout's exact version."""
    if CI:
        return False
    desc = ROOT / FW_S3 / 'build/project_description.json'
    if not desc.is_file():
        return False
    try:
        built = json.loads(desc.read_text(encoding='utf-8')).get('project_version')
    except (OSError, ValueError):
        return False
    sys.path.insert(0, str(ROOT / 'tools'))
    import version
    return built == version.full()


def plan_fw_package(jobs):
    """Reconfigure when the cached version differs (or in CI), build, package."""
    options = () if fw_version_matches() else ('reconfigure',)
    build = idf_build(FW_S3, *options)(jobs)
    return [*build, Step('package', ['python', 'tools/package_fw.py'], env=build[0].env, kind='build')]


def plan_hil_unit(_jobs):
    return [
        Step('bench library unit tests', [python(), '-m', 'unittest', 'discover', '-s', 'bench/tests', '-t', '.'],
             ROOT / 'host/test'),
        Step('HIL harness unit tests',
             [python(), '-m', 'pytest', '-c', 'host/test/hil/pytest.ini', 'host/test/hil/tests']),
        Step('HIL runner tests', [python(), '-m', 'unittest', 'discover', '-s', 'tools/tests/hil']),
        Step('Bench firmware tool tests', [python(), '-m', 'unittest', 'discover', '-s', 'tools/tests', '-p', 'test_bench_fw.py']),
        Step('WSL lending tests', [python(), '-m', 'unittest', 'discover', '-s', 'tools/tests', '-p', 'test_wsl_serial.py']),
    ]


def plan_gen(jobs):
    need_yaml()
    return [
        Step('generated files are current', [python(), 'tools/gen/gen.py', '--check']),
        Step('vendor manifest is valid', [python(), 'tools/vendor.py', '--check']),
        Step('hwcaps generated files are current', [python(), 'tools/hwcaps/gen.py', '--check']),
        Step('versions match VERSION', [python(), 'tools/version.py', '--check']),
        Step('generator tests', [python(), '-m', 'unittest', 'discover', '-s', 'tools/gen/tests']),
        Step('hwcaps generator tests', [python(), '-m', 'unittest', 'discover', '-s', 'tools/hwcaps/tests']),
        Step('validate.py tests', [python(), '-m', 'unittest', 'discover', '-s', 'tools/tests']),
        Step('Python frame reference', [python(), 'firmware/test/uart_comm/protocol.py']),
        Step('GUI Theme is current', [python(), 'host/gui/theme/gen_theme.py', '--check']),
        Step('GUI Theme generator tests', [python(), '-m', 'unittest', 'discover',
                                           '-s', 'host/gui/theme', '-p', 'test_*.py']),
        Step('third-party notices are current', [python(), 'host/gui/notices/gen_notices.py', '--check']),
        Step('firmware notices are current', [python(), 'host/gui/notices/gen_notices.py', '--check',
                                              '--manifest', f'{FW_S3}/notices/notices.json',
                                              '--output', f'{FW_S3}/notices/THIRD_PARTY_NOTICES.txt']),
        Step('CLI and agent package notices are current', [python(), 'host/gui/notices/gen_notices.py', '--check',
                                                           '--manifest', 'host/notices/notices.json',
                                                           '--output', 'host/notices/THIRD_PARTY_NOTICES.txt']),
        Step('notices generator tests', [python(), '-m', 'unittest', 'discover',
                                         '-s', 'host/gui/notices', '-p', 'test_*.py']),
    ]


def windows_ccache_dir(env=None):
    src = os.environ if env is None else env
    local_app_data = src.get('LOCALAPPDATA', '')
    if not local_app_data:
        return None
    return Path(local_app_data) / 'drivelink' / 'tools' / f'ccache-{CCACHE_WIN_VERSION}'


def windows_ccache_exe(env=None):
    directory = windows_ccache_dir(env)
    return directory / 'ccache.exe' if directory is not None else None


def find_ccache(env=None, *, windows=None):
    """Find ccache for the host OS (Windows uses only the pinned tools dir)."""
    is_win = WINDOWS if windows is None else windows
    src = os.environ if env is None else env
    if src.get('CCACHE_DISABLE') == '1':
        return None
    if is_win:
        exe = windows_ccache_exe(src)
        return exe.as_posix() if exe is not None and exe.is_file() else None
    return shutil.which('ccache', path=src.get('PATH'))


def default_ccache_dir(env=None, *, windows=None):
    is_win = WINDOWS if windows is None else windows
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
    is_win = WINDOWS if windows is None else windows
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
    merged.setdefault('CCACHE_BASEDIR', str(basedir if basedir is not None else ROOT))
    merged.setdefault('CCACHE_NOHASHDIR', '1')
    merged.setdefault('CCACHE_COMPILERCHECK', 'content')
    merged.setdefault('CCACHE_MAXSIZE', CCACHE_LOCAL_MAXSIZE)
    return merged


def wsl_path(path):
    """Convert a Windows Path (or string) to its /mnt/<drive>/... WSL path."""
    posix = Path(path).as_posix()
    if len(posix) >= 2 and posix[1] == ':' and posix[0].isalpha():
        return f'/mnt/{posix[0].lower()}{posix[2:]}'
    return posix


def plan_native(jobs):
    need_yaml()
    # The generator fixtures run Python at build time.
    return cmake_native_steps('firmware/test/native', jobs, [f'-DPython3_EXECUTABLE={python()}'])


def plan_aux_native(jobs):
    return cmake_native_steps('aux_controller/test/native', jobs, [])


def cmake_native_steps(source, jobs, extra):
    """Configure, build and test a native CMake test project with the native
    compilers (UCRT64 GCC on Windows)."""
    build = f'{source}/build'
    cmake, ctest = 'cmake', 'ctest'
    options = []
    if WINDOWS:
        # Name every tool so Strawberry (or Qt's MinGW) cannot win via PATH.
        cmake = (QT_DIRS[1] / 'cmake.exe').as_posix()
        ctest = (QT_DIRS[1] / 'ctest.exe').as_posix()
        ninja = (QT_DIRS[2] / 'ninja.exe').as_posix()
        cc, cxx = [(UCRT_BIN / name).as_posix() for name in ('gcc.exe', 'g++.exe')]
        missing = [tool for tool in (cmake, ctest, ninja, cc, cxx) if not Path(tool).is_file()]
        if missing:
            raise Unavailable('native tests need MSYS2 UCRT64 GCC 16.2 and Qt CMake/Ninja; '
                              'missing: ' + ', '.join(missing))
        env = dict(os.environ)
        env['PATH'] = ';'.join([str(UCRT_BIN), *map(str, QT_DIRS[1:]), env['PATH']])
        env = ccache_env(env)
        build += '/ucrt64'  # never reuse a Strawberry CMake cache or object
        options = [f'-DCMAKE_C_COMPILER={cc}', f'-DCMAKE_CXX_COMPILER={cxx}',
                   f'-DCMAKE_MAKE_PROGRAM={ninja}']
    else:
        need('cmake', 'ctest', 'ninja', 'gcc', 'g++')
        env = ccache_env()
    return [
        Step('configure', [cmake, '-S', source, '-B', build, '-G', 'Ninja',
                           *extra, *options], env=env, kind='build'),
        Step('build', [cmake, '--build', build, '--parallel', jobs], env=env, kind='build'),
        Step('test', [ctest, '--test-dir', build, '--output-on-failure'], env=env, kind='test'),
    ]


def ctest_jobs(jobs, cap=4):
    """Cap CTest parallelism so offscreen Qt and vdev processes don't oversubscribe."""
    return str(max(1, min(cap, int(jobs))))


def deps_cache_key():
    """Short hash of pinned FetchContent specs so shared caches rotate on updates."""
    digest = hashlib.sha256()
    for rel in ('host/cmake/Dependencies.cmake', 'host/cmake/Json.cmake', 'host/cmake/Yaml.cmake'):
        file = ROOT / rel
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
        set_linux_var('CCACHE_BASEDIR', basedir or wsl_path(ROOT))
        merged.setdefault('CCACHE_NOHASHDIR', '1')
        merged.setdefault('CCACHE_COMPILERCHECK', 'content')
        merged.setdefault('CCACHE_MAXSIZE', CCACHE_LOCAL_MAXSIZE)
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


def plan_host(preset, configure_preset, jobs, env=None, ctest_cap=4):
    superbuild = ROOT / 'host/superbuild'
    configure = ['cmake', '--preset', configure_preset]
    deps = (env if env is not None else os.environ).get('DRIVELINK_DEPS_CACHE')
    if deps:
        deps_arg = deps.replace('\\', '/') if WINDOWS else deps
        configure.append(f'-DFETCHCONTENT_BASE_DIR={deps_arg}')
    return [
        Step('configure', configure, superbuild, env, kind='build'),
        Step('build', ['cmake', '--build', '--preset', preset, '--parallel', jobs], superbuild, env, kind='build'),
        Step('test', ['ctest', '--preset', preset, '--parallel', ctest_jobs(jobs, cap=ctest_cap), '-E', '^host-integration$'],
             superbuild, env, kind='test'),
        Step('integration (verbose)', ['ctest', '--preset', preset, '-V', '-R', '^host-integration$',
                                      '--no-tests=error'], superbuild, env, kind='test'),
        Step('installed packages', [python(), 'host/test/install_smoke.py', '--build',
                                    f'host/superbuild/build/{preset}'], ROOT, env, kind='test'),
    ]


def plan_host_win(jobs):
    missing = [str(d) for d in QT_DIRS if not d.is_dir()]
    if missing:
        raise Unavailable('Qt tools not found: ' + ', '.join(missing))
    env = dict(os.environ)
    env['PATH'] = ';'.join([*map(str, QT_DIRS), env['PATH']])
    # Fail explicitly if the selected directory contains another compiler;
    # neither runner PATH defaults nor another MinGW kit enforce our floor.
    compiler = QT_DIRS[0] / 'g++.exe'
    try:
        version = subprocess.run([str(compiler), '-dumpfullversion'], env=env,
                                 capture_output=True, text=True, check=True).stdout.strip()
    except (OSError, subprocess.CalledProcessError) as error:
        raise Unavailable(f'cannot query Qt MinGW compiler {compiler}: {error}') from error
    if version != '13.1.0':
        raise Unavailable(f'host-win requires Qt MinGW GCC 13.1.0, found {version!r}')
    env = ccache_env(env)
    return plan_host('windows-mingw', 'windows-mingw', jobs, env, ctest_cap=2)


ISCC_DIRS = [Path(os.environ.get('LOCALAPPDATA', '')) / 'Programs/Inno Setup 6',
             Path('C:/Program Files (x86)/Inno Setup 6')]


def plan_installer(jobs):
    """The Release staging directory, its self-contained smoke and the installer."""
    plan_host_win(jobs)  # the same Qt MinGW 13.1 prerequisites
    iscc = shutil.which('ISCC') or next((str(d / 'ISCC.exe') for d in ISCC_DIRS if (d / 'ISCC.exe').is_file()), None)
    if not iscc:
        raise Unavailable('Inno Setup 6 not found; run: winget install --id JRSoftware.InnoSetup -e')
    env = dict(os.environ)
    env['PATH'] = ';'.join([*map(str, QT_DIRS), env['PATH']])
    env = ccache_env(env)
    return [
        Step('build and stage', [python(), 'tools/package_win.py', '--jobs', jobs, '--no-smoke', '--no-installer'],
             env=env, kind='build'),
        Step('staged smoke', [python(), 'tools/package_win.py', '--smoke-only'],
             env=env, kind='test'),
        Step('Inno Setup installer', [python(), 'tools/package_win.py', '--installer-only', '--iscc', iscc],
             env=env, kind='build'),
    ]


def worktree_key():
    return f'{ROOT.name}-{hashlib.sha256(str(ROOT).encode()).hexdigest()[:8]}'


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
    if not WINDOWS:
        need('cmake', 'ninja', 'g++')
        probe = subprocess.run(['sh', str(ROOT / 'tools/setup_linux.sh'), '--check', profile],
                               capture_output=True, text=True, errors='replace')
        if probe.returncode != 0:
            raise Unavailable(hint)
        return None
    distro = os.environ.get('DRIVELINK_WSL_DISTRO')
    wsl = ['wsl.exe', *(['-d', distro] if distro else [])]
    env = dict(os.environ, WSL_UTF8='1')
    need('wsl.exe')
    wk = worktree_key()
    probe = subprocess.run(
        [*wsl, '--cd', str(ROOT), '--exec', 'sh', '-c',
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
        raise Unavailable(f'WSL: {hint}')
    return wsl, env, home, wt_cache, wsl_ccache


def plan_host_linux(jobs):
    probe = linux_probe()
    if probe is None:
        return plan_host('linux', 'linux', jobs, env=ccache_env())
    # From Windows the Linux build runs in WSL. Both the `src` symlink and the
    # build dir live under ~/.cache/drivelink/<worktree_key>/ (Linux fs, outside
    # /tmp), so CCACHE_BASEDIR shares hits across worktrees with no rename locks.
    wsl, env, home, wt_cache, wsl_ccache = probe
    env = wsl_cache_env(env, home, basedir=wt_cache, ccache=wsl_ccache)
    src = f'{wt_cache}/src'
    build = f'{wt_cache}/host-linux'
    deps = env['DRIVELINK_DEPS_CACHE']

    def inside(title, cwd, *command, kind='test'):
        return Step(title, [*wsl, '--cd', str(cwd), '--exec', *command], env=env, kind=kind)
    superbuild = ROOT / 'host/superbuild'
    return [
        inside('configure', superbuild, 'cmake', '--preset', 'linux', '-S', f'{src}/host/superbuild',
               '-B', build, f'-DFETCHCONTENT_BASE_DIR={deps}', kind='build'),
        inside('build', superbuild, 'cmake', '--build', build, '--parallel', jobs, kind='build'),
        inside('test', superbuild, 'ctest', '--test-dir', build, '--output-on-failure',
               '--parallel', ctest_jobs(jobs), '-E', '^host-integration$', '-LE', 'agent', kind='test'),
        inside('integration (verbose)', superbuild, 'ctest', '--test-dir', build, '-V',
               '-R', '^host-integration$', '--no-tests=error', kind='test'),
        inside('installed packages', ROOT, 'python3', 'host/test/install_smoke.py', '--build', build, kind='test'),
    ]


def plan_agent(jobs):
    """drivelink-agent: the GUI-less superbuild, then the tests labelled `agent`."""
    probe = linux_probe('agent')
    superbuild = ROOT / 'host/superbuild'
    test = ['ctest', '--output-on-failure', '-L', 'agent', '--no-tests=error']
    if probe is None:
        env = ccache_env()
        build = superbuild / 'build/linux-no-gui'
        configure = ['cmake', '--preset', 'linux-no-gui']
        deps = env.get('DRIVELINK_DEPS_CACHE')
        if deps:
            configure.append(f'-DFETCHCONTENT_BASE_DIR={deps}')
        return [
            Step('configure', configure, superbuild, env, kind='build'),
            Step('build', ['cmake', '--build', str(build), '--parallel', jobs], superbuild, env, kind='build'),
            Step('test', [*test[:1], '--test-dir', str(build), *test[1:]], superbuild, env, kind='test'),
        ]
    # As host-linux: the WSL build directory is on the Linux filesystem.
    wsl, env, home, wt_cache, wsl_ccache = probe
    env = wsl_cache_env(env, home, basedir=wt_cache, ccache=wsl_ccache)
    src = f'{wt_cache}/src'
    build = f'{wt_cache}/agent'
    deps = env['DRIVELINK_DEPS_CACHE']

    def inside(title, *command, kind='test'):
        return Step(title, [*wsl, '--cd', str(superbuild), '--exec', *command], env=env, kind=kind)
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
    if not WINDOWS:
        sys.path.insert(0, str(ROOT / 'tools'))
        import package_linux
        profile = 'host' if package_linux.gui_supported(*package_linux.os_release()) else 'agent'
    probe = linux_probe(profile)
    if probe is None:
        base = ['python3', 'tools/package_linux.py']
        env = ccache_env()
    else:
        # WSL's git cannot read a Windows worktree: pass this checkout's version.
        # The stage needs a Linux filesystem (dpkg-deb checks file modes).
        wsl, env, home, wt_cache, wsl_ccache = probe
        env = wsl_cache_env(env, home, basedir=wt_cache, ccache=wsl_ccache)
        sys.path.insert(0, str(ROOT / 'tools'))
        import version
        env = dict(env, DRIVELINK_VERSION_FULL=version.full(),
                   DRIVELINK_SOURCE_DIR=f'{wt_cache}/src',
                   WSLENV=':'.join(filter(None, [env.get('WSLENV'), 'DRIVELINK_VERSION_FULL', 'DRIVELINK_SOURCE_DIR'])))
        build = f'{wt_cache}/linux-release'
        base = [*wsl, '--cd', str(ROOT), '--exec', 'python3', 'tools/package_linux.py', '--build-dir', build]
    return [
        Step('build and stage', [*base, '--jobs', jobs, '--stage-only'], env=env, kind='build'),
        Step('staged smoke', [*base, '--smoke-only'], env=env, kind='test'),
        Step('create .deb packages', [*base, '--pack-only'], env=env, kind='build'),
    ]


def plan_apt_repo(jobs):
    """The H3d apt repository built from the `deb` check's packages (build/deb, or
    DRIVELINK_APT_DEBS: CI passes every release's) with a throwaway key, then
    checked by apt itself: signature, indices, resolution, and that another key,
    no signature or a changed index is refused."""
    probe = linux_probe('base')
    debs = os.environ.get('DRIVELINK_APT_DEBS') or 'build/deb'
    if probe is None:
        need('gpg', 'dpkg-deb', 'apt-get')
        out = (ROOT / 'build/apt').as_posix()
        wrap, env = [], None
    else:
        # The repository is written on the Linux filesystem (pool copies, file modes).
        wsl, env, home, wt_cache, _ = probe
        out = f'{wt_cache}/apt-repo'
        wrap = [*wsl, '--cd', str(ROOT), '--exec']
    key = f'{out}-key.asc'
    tool = [*wrap, 'python3', 'tools/apt_repo.py']
    complete = []
    if CI:
        arches = os.environ.get('DRIVELINK_APT_ARCHES', '').strip()
        complete = ['--complete', *arches.split()] if arches else ['--complete']
    return [
        Step('build (throwaway key)', [*tool, 'build', '--debs', debs, '--out', out, '--clean',
                                       '--throwaway-key', '--public-key-out', key, *complete], env=env, kind='build'),
        Step('verify with apt', [*tool, 'verify', '--repo', out, '--key', key], env=env, kind='test'),
    ]


ROS_PHASES = [
    ('superbuild (agent, vdev, cli)', 'superbuild', 'build'),
    ('colcon build', 'build', 'build'),
    ('colcon test', 'test', 'test'),
]


def version_env(env):
    """env plus DRIVELINK_VERSION_FULL (passed through WSLENV): a Linux build of a
    Windows worktree cannot ask git for the version."""
    sys.path.insert(0, str(ROOT / 'tools'))
    import version
    env = dict(env or os.environ, DRIVELINK_VERSION_FULL=version.full())
    env['WSLENV'] = ':'.join(filter(None, [env.get('WSLENV'), 'DRIVELINK_VERSION_FULL', 'DRIVELINK_JOBS']))
    return env


def plan_ros(jobs):
    """drivelink_hardware (H4a): the agent, vdev and CLI from the superbuild, then
    colcon build and test of protocol/, host/libdrivelink and host/ros against
    the installed ROS 2 (Lyrical in WSL; the ROS image's distribution in CI)."""
    probe = linux_probe('ros')
    if probe is None:
        build, wrap, env = (ROOT / 'build/ros').as_posix(), [], ccache_env()
        argv_prefix = [*wrap, 'sh', 'tools/ros_check.sh']
    else:
        wsl, env, home, wt_cache, wsl_ccache = probe
        env = wsl_cache_env(env, home, basedir=wt_cache, ccache=wsl_ccache)
        build = f'{wt_cache}/ros'
        src = f'{wt_cache}/src'
        argv_prefix = [*wsl, '--exec', 'sh', '-c',
                       'cd "$1" && shift && exec sh tools/ros_check.sh "$@"', '--', src]
    env = dict(version_env(env), DRIVELINK_JOBS=jobs)
    return [Step(title, [*argv_prefix, phase, build], env=env, warning_free=True, kind=kind)
            for title, phase, kind in ROS_PHASES]


def need_docker():
    need('docker')
    alive = subprocess.run(['docker', 'info', '--format', '{{.ServerVersion}}'],
                           capture_output=True, text=True, errors='replace')
    if alive.returncode != 0:
        raise Unavailable('Docker is not running: start Docker Desktop or the Docker daemon')


def plan_ros_jazzy(jobs):
    """Run the source checks in Docker with a read-only checkout and a build volume."""
    need_docker()
    image = 'drivelink-ros:jazzy'
    env = dict(version_env(None), DRIVELINK_JOBS=jobs)
    deps = f'/cache/deps-{deps_cache_key()}'
    run = ['docker', 'run', '--rm', '-v', f'{ROOT}:/src:ro', '-w', '/src',
           '-v', 'drivelink-ros-jazzy:/cache', '-e', 'DRIVELINK_VERSION_FULL', '-e', 'DRIVELINK_JOBS',
           '-e', 'CCACHE_DIR=/cache/ccache', '-e', 'CCACHE_BASEDIR=/src', '-e', 'CCACHE_NOHASHDIR=1',
           '-e', f'DRIVELINK_DEPS_CACHE={deps}', image]
    build = f'/cache/{worktree_key()}'
    return [Step('image (ros:jazzy + setup_linux.sh ros)',
                 ['docker', 'build', '-q', '-t', image, '--build-arg', 'DISTRO=jazzy',
                  '-f', str(ROOT / 'tools/ros.Dockerfile'), str(ROOT / 'tools')], env=env, kind='build'),
            *(Step(title, [*run, 'sh', 'tools/ros_check.sh', phase, build], env=env, warning_free=True, kind=kind)
              for title, phase, kind in ROS_PHASES)]


def ros_deb_docker():
    need_docker()
    out = ROOT / 'build/ros-debs'
    out.mkdir(parents=True, exist_ok=True)
    return ['docker', 'run', '--rm', '-v', f'{ROOT}:/src:ro', '-w', '/src', '-v', f'{out}:/out']


def plan_ros_deb(jobs):
    package = ['python3', 'tools/package_ros.py', '--jobs', jobs]
    if CI:
        return [Step('Bloom build', package, warning_free=True, kind='build')]
    run = [*ros_deb_docker(), '-v', 'drivelink-ros-deb-cache:/cache',
           '-e', 'CCACHE_DIR=/cache/ccache', '-e', 'DRIVELINK_DEPS_CACHE=/cache/deps']
    env = version_env(None)
    steps = []
    for distro in ('jazzy', 'lyrical'):
        image = f'drivelink-ros-deb:{distro}'
        steps.extend((
            Step(f'{distro} package build image',
                 ['docker', 'build', '-q', '-t', image, '--build-arg', f'DISTRO={distro}',
                  '--build-arg', 'PROFILE=ros-deb', '-f', str(ROOT / 'tools/ros.Dockerfile'),
                  str(ROOT / 'tools')], kind='build'),
            Step(f'{distro} Bloom build', [*run, '-e', 'DRIVELINK_VERSION_FULL', image,
                                          *package, '--out', f'/out/{distro}'],
                 env=env, warning_free=True, kind='build'),
        ))
    return steps


def plan_ros_deb_install(jobs):
    smoke = ['python3', 'host/test/apt_repo_smoke.py', '--ros']
    if CI:
        return [Step('signed apt install and launch', [*smoke, '--repo', 'apt-repo/apt',
                                                      '--key', 'apt-repo/apt-key.asc'], kind='test')]
    run = ros_deb_docker()
    smoke += ['--repo', '/out/apt', '--key', '/out/apt-key.asc']
    image = 'drivelink-ros-deb:jazzy'
    deps = f'/cache/deps-{deps_cache_key()}'
    pkg_cmd = [*run, '-e', 'DRIVELINK_VERSION_FULL', '-v', 'drivelink-ros-jazzy:/cache',
               '-e', 'CCACHE_DIR=/cache/ccache', '-e', 'CCACHE_BASEDIR=/src', '-e', 'CCACHE_NOHASHDIR=1',
               '-e', f'DRIVELINK_DEPS_CACHE={deps}', image,
               'python3', 'tools/package_linux.py', '--out', '/out/linux-jazzy',
               '--build-dir', f'/cache/{worktree_key()}/linux-release']
    pkg_env = version_env(None)
    return [
        Step('Ubuntu 24.04 agent and CLI build and stage', [*pkg_cmd, '--jobs', jobs, '--stage-only'],
             env=pkg_env, kind='build'),
        Step('Ubuntu 24.04 agent and CLI staged smoke', [*pkg_cmd, '--smoke-only'],
             env=pkg_env, kind='test'),
        Step('Ubuntu 24.04 agent and CLI .deb packages', [*pkg_cmd, '--pack-only'],
             env=pkg_env, kind='build'),
        Step('sign the two suites (throwaway key)',
             [*run, image, 'python3', 'tools/apt_repo.py', 'build', '--debs', 'build/deb',
              '--debs', '/out/linux-jazzy', '--debs', '/out/jazzy', '--debs', '/out/lyrical',
              '--out', '/out/apt', '--clean', '--throwaway-key', '--public-key-out', '/out/apt-key.asc'],
             kind='build'),
        *(Step(f'{distro} signed apt install and launch',
               [*run, '-v', f'drivelink-apt-cache-{distro}:/var/cache/apt/archives', f'ros:{distro}',
                'sh', '-c', 'rm -f /etc/apt/apt.conf.d/docker-clean && exec "$@"', '--', *smoke],
               kind='test')
          for distro in ('jazzy', 'lyrical')),
    ]


def plan_guide(jobs):
    need_yaml()
    need('node', 'npm')
    if not (ROOT / 'guide/node_modules').is_dir():
        raise Unavailable('guide npm dependencies missing; run: npm --prefix guide ci')
    return [
        Step('guide unit tests', [python(), '-m', 'unittest', 'discover', '-s', 'guide/tests'], kind='test'),
        Step('build Astro guide and search', [python(), 'tools/guide.py', 'build'], warning_free=True, kind='build'),
        Step('check the built guide', [python(), 'tools/guide.py', 'check'], kind='test'),
    ]


NOLOG = ['-B', 'build_variant', '-D', 'SDKCONFIG=build_variant/sdkconfig',
         '-D', 'SDKCONFIG_DEFAULTS=sdkconfig.defaults;sdkconfig.ci.nolog']

# The S3 aux target's two board files, each in its own build directory under
# aux_controller/targets/esp32s3/build/.
AUX_S3_SPI = ['-B', 'build/spi', '-D', 'SDKCONFIG=build/spi/sdkconfig', '-D', 'SDKCONFIG_DEFAULTS=sdkconfig.defaults']
AUX_S3_I2C = ['-B', 'build/i2c', '-D', 'SDKCONFIG=build/i2c/sdkconfig',
              '-D', 'SDKCONFIG_DEFAULTS=sdkconfig.defaults;sdkconfig.board_i2c']


def plan_aux_s3(jobs):
    app = 'aux_controller/targets/esp32s3'
    return idf_build(app, *AUX_S3_SPI)(jobs) + idf_build(app, *AUX_S3_I2C)(jobs)

# Per-check input pathspecs so unchanged subsystems reuse their last pass.
AUX_MOTOR_INPUTS = (
    'firmware/components/cascade', 'firmware/components/pid', 'firmware/components/velocity_estimator',
)
HOST_COMMON_INPUTS = (
    'host/superbuild', 'host/cmake', 'host/libdrivelink', 'host/config_yaml', 'host/vdev', 'host/cli', 'host/test',
    'protocol', 'hwcaps', 'firmware/components', 'aux_controller/common', 'firmware/test/uart_comm/protocol.py',
    'firmware/test/native/third_party/doctest', 'cmake', 'VERSION', 'LICENSE', 'NOTICE', 'tools/validate.py',
)
FW_PROJECT_INPUTS = (
    FW_S3, 'firmware/components', 'firmware/platforms/esp_idf', 'protocol', 'hwcaps',
    'cmake/DriveLinkVersion.cmake', 'VERSION', 'tools/validate.py',
)
FW_APP_INPUTS = (*FW_PROJECT_INPUTS, f':(exclude){FW_S3}/notices')

CHECKS = [
    Check('gen', 'generated files and Theme, generator tests, Python frame reference', plan_gen, reads_docs=True),
    Check('hil-unit', 'hardware-free bench library, pytest harness and runner tests', plan_hil_unit,
          inputs=('host/test', 'tools/hil.py', 'tools/bench_fw.py', 'tools/wsl_serial.py',
                  'tools/tests/hil', 'tools/tests/test_bench_fw.py', 'tools/tests/test_wsl_serial.py',
                  'tools/validate.py', 'docs/bench.example.toml',
                  'firmware/test/uart_comm', f'{FW_S3}/partitions.csv', 'protocol',
                  # the inventory test reads the S3 board's generated pin table
                  'hwcaps/defs/boards')),
    Check('guide', 'user guide build, search, links and unit tests', plan_guide, reads_docs=True,
          inputs=('guide', 'protocol/defs', 'tools/gen', 'tools/guide.py', 'tools/version.py',
                  'tools/setup_linux.sh', 'tools/validate.py', 'host/gui/theme', 'packaging/apt',
                  'VERSION', 'LICENSE', 'NOTICE')),
    Check('native', 'native unit tests (firmware/test/native)', plan_native,
          inputs=('firmware/test/native', 'firmware/components', 'protocol', 'hwcaps',
                  'aux_controller/common', 'aux_controller/test/support',
                  'tools/gen', 'tools/hwcaps', 'tools/setup_linux.sh', 'tools/validate.py')),
    Check('aux-native', 'aux firmware native tests (aux_controller/test/native)', plan_aux_native,
          inputs=('aux_controller', 'protocol', 'firmware/test/native/third_party/doctest',
                  *AUX_MOTOR_INPUTS,
                  'hwcaps', 'tools/hwcaps',
                  'cmake/DriveLinkVersion.cmake', 'VERSION', 'tools/setup_linux.sh', 'tools/validate.py')),
    Check('host-win', 'host build and tests, Qt MinGW', plan_host_win, windows_only=True,
          inputs=('host', ':(exclude)host/ros', ':(exclude)host/agent', 'protocol', 'hwcaps', 'firmware/components',
                  'aux_controller/common', 'firmware/test/uart_comm/protocol.py',
                  'firmware/test/native/third_party/doctest',
                  'cmake', 'VERSION', 'LICENSE', 'NOTICE', 'tools/setup_windows.py', 'tools/validate.py')),
    Check('installer', 'Release staging, self-contained smoke and Inno Setup installer', plan_installer,
          windows_only=True,
          inputs=('host', ':(exclude)host/ros', ':(exclude)host/agent', ':(exclude)host/test',
                  'protocol', 'hwcaps', 'firmware/components', 'aux_controller/common', 'cmake', 'VERSION', 'LICENSE', 'NOTICE',
                  'tools/package_win.py', 'tools/package_common.py', 'tools/setup_windows.py',
                  'tools/version.py', 'tools/validate.py')),
    Check('host-linux', 'host build and tests, Linux (through WSL on Windows)', plan_host_linux,
          inputs=('host', ':(exclude)host/ros', 'protocol', 'hwcaps', 'firmware/components', 'aux_controller/common',
                  'firmware/test/uart_comm/protocol.py', 'firmware/test/native/third_party/doctest',
                  'cmake', 'VERSION', 'LICENSE', 'NOTICE', 'tools/setup_linux.sh', 'tools/validate.py'),
          locks=('linux-deps',)),
    Check('agent', 'agent build, unit and integration tests (through WSL on Windows)', plan_agent,
          inputs=(*HOST_COMMON_INPUTS, 'host/agent', 'tools/setup_linux.sh'),
          locks=('linux-deps',)),
    Check('deb', 'Linux release, staged smoke and the .deb packages (through WSL on Windows)', plan_deb,
          inputs=('host', ':(exclude)host/ros', ':(exclude)host/test', 'protocol', 'hwcaps', 'firmware/components',
                  'aux_controller/common', 'cmake', 'VERSION', 'LICENSE', 'NOTICE', 'tools/package_linux.py',
                  'tools/package_common.py', 'tools/version.py', 'tools/setup_linux.sh', 'tools/validate.py'),
          locks=('linux-deps',), artifacts_dir='build/deb', artifacts_glob='*.deb'),
    Check('apt-repo', 'apt repository from the .deb packages, checked by apt (through WSL on Windows)',
          plan_apt_repo,
          inputs=('host', ':(exclude)host/ros', ':(exclude)host/test', 'protocol', 'hwcaps', 'firmware/components',
                  'aux_controller/common', 'cmake', 'VERSION', 'LICENSE', 'NOTICE', 'packaging/apt',
                  'tools/package_linux.py',
                  'tools/package_common.py', 'tools/apt_repo.py', 'tools/version.py',
                  'tools/setup_linux.sh', 'tools/validate.py'),
          after=('deb',)),
    Check('ros', 'drivelink_hardware: colcon build and tests on ROS 2 (Lyrical through WSL on Windows)',
          plan_ros,
          inputs=(*HOST_COMMON_INPUTS, 'host/agent', 'host/ros',
                  'tools/ros_check.sh', 'tools/ros.Dockerfile', 'tools/setup_linux.sh', 'tools/version.py'),
          locks=('linux-deps',)),
    Check('ros-jazzy', 'drivelink_hardware: the ros check on ROS 2 Jazzy in Docker (ros:jazzy)', plan_ros_jazzy,
          inputs=(*HOST_COMMON_INPUTS, 'host/agent', 'host/ros',
                  'tools/ros_check.sh', 'tools/ros.Dockerfile', 'tools/setup_linux.sh', 'tools/version.py'),
          locks=('docker-ros-jazzy',)),
    Check('ros-deb', 'Bloom Debian packages for Jazzy and Lyrical in Docker', plan_ros_deb,
          inputs=('protocol', 'hwcaps', 'host/libdrivelink', 'host/ros', 'host/cmake/Dependencies.cmake',
                  'host/notices', 'cmake/DriveLinkVersion.cmake', 'VERSION', 'LICENSE', 'NOTICE',
                  'tools/package_ros.py', 'tools/ros_packages.py', 'tools/package_linux.py',
                  'tools/package_common.py', 'tools/apt_repo.py', 'tools/version.py',
                  'tools/setup_linux.sh', 'tools/ros.Dockerfile', 'tools/validate.py'),
          artifacts_dir='build/ros-debs', artifacts_glob='**/*.deb'),
    Check('ros-deb-install', 'install the signed ROS packages and run the packaged launch in Docker',
          plan_ros_deb_install,
          inputs=('host', 'protocol', 'hwcaps', 'firmware/components', 'aux_controller/common', 'cmake', 'VERSION',
                  'LICENSE', 'NOTICE', 'packaging/apt',
                  'tools/package_linux.py', 'tools/package_ros.py', 'tools/ros_packages.py',
                  'tools/package_common.py', 'tools/apt_repo.py', 'tools/version.py',
                  'tools/setup_linux.sh', 'tools/ros.Dockerfile', 'tools/validate.py'),
          after=('deb', 'ros-deb'),
          locks=('docker-ros-jazzy',)),
    # Each IDF app is built from inside its directory, so every relative path
    # (build dir, sdkconfig, defaults files) resolves against the app.
    Check('fw-s3', 'ESP32-S3 firmware build, zero warnings', idf_build(FW_S3),
          build_dir=ROOT / FW_S3 / 'build', inputs=FW_APP_INPUTS,
          locks=(f'{FW_S3}/build',)),
    Check('fw-nolog', 'firmware build with console logs off, zero warnings',
          idf_build(FW_S3, *NOLOG), build_dir=ROOT / FW_S3 / 'build_variant', inputs=FW_APP_INPUTS),
    Check('fw-s3-hil-app', 'ESP32-S3 HIL test app build, zero warnings', idf_build('firmware/test/uart_comm'),
          build_dir=ROOT / 'firmware/test/uart_comm/build',
          inputs=('firmware/test/uart_comm', 'firmware/components', 'protocol',
                  'firmware/platforms/esp_idf/uart_comm', 'firmware/platforms/esp_idf/rtos_util',
                  'firmware/platforms/esp_idf/core_os/src/clock.cpp',
                  'cmake/DriveLinkVersion.cmake', 'VERSION', 'tools/validate.py')),
    Check('aux-s3', 'ESP32-S3 aux target builds (SPI and I2C board), zero warnings', plan_aux_s3,
          build_dir=ROOT / 'aux_controller/targets/esp32s3/build',
          inputs=('aux_controller/targets/esp32s3', 'aux_controller/common', 'protocol', *AUX_MOTOR_INPUTS,
                  'firmware/platforms/esp_idf/motor_hal', 'firmware/platforms/esp_idf/rotary_encoder_hal',
                  'firmware/platforms/esp_idf/servo_hal', 'firmware/components/rtos_util',
                  'firmware/components/core_os/backend/freertos', 'firmware/platforms/esp_idf/rtos_util',
                  'firmware/components/core_os/include/core_os/clock.hpp',
                  'firmware/platforms/esp_idf/core_os/src/clock.cpp',
                  'cmake/DriveLinkVersion.cmake', 'VERSION', 'tools/validate.py')),
    Check('fw-s3-package', 'ESP32-S3 release package (merged image, parts, OTA app, notices)',
          plan_fw_package,
          inputs=(*FW_PROJECT_INPUTS, 'LICENSE', 'NOTICE', 'tools/package_fw.py',
                  'tools/package_common.py', 'tools/version.py'),
          locks=(f'{FW_S3}/build',)),
]


# CI jobs of .github/workflows/ci.yml (tag-only jobs aside): the checks each
# runs and the jobs it needs. `--affected` turns changed files into these
# jobs' run flags and architecture matrices.
@dataclasses.dataclass(frozen=True)
class CiJob:
    checks: tuple
    needs: tuple = ()
    inputs: tuple = ()  # pathspecs of the job's own steps that are not validate.py checks


CI_JOBS = {
    'host-windows-tests': CiJob(('host-win',)),
    'host-windows-package': CiJob(('installer',)),
    'host-linux-tests': CiJob(('host-linux',)),
    'agent': CiJob(('agent',)),
    'ros': CiJob(('ros',)),
    'linux-package': CiJob(('deb',)),
    'linux-install': CiJob(('deb',), needs=('linux-package',),  # installs the job's .deb
                           inputs=('host/test/installed_packages_smoke.py',
                                   'host/test/installed_gui_smoke.py')),
    'ros-deb': CiJob(('ros-deb',)),
    'apt-repo': CiJob(('apt-repo',), needs=('linux-package', 'ros-deb')),
    'apt-install': CiJob(('ros-deb-install',), needs=('apt-repo',)),
    'firmware': CiJob(('fw-nolog', 'fw-s3-hil-app')),
    'aux-s3': CiJob(('aux-s3',)),
    'firmware-package': CiJob(('fw-s3-package',)),
    'guide-preview': CiJob(('guide',), needs=('host-linux-tests', 'firmware-package', 'apt-repo'),
                           inputs=('tools/apt_repo.py', 'tools/package_fw.py')),
    'hil-unit': CiJob(('hil-unit',)),
    'native-tests': CiJob(('gen', 'native', 'aux-native')),
}

# Architecture matrices in .github/workflows/ci.yml. PRs run amd64; pushes,
# tags, workflow_dispatch, and PRs labelled ci:full (every job) run every cell.
CI_ARCHES = ('amd64', 'arm64')
PR_ARCHES = ('amd64',)
CI_MATRICES = {
    'linux-package': (
        {'release': '26.04', 'arch': 'amd64', 'runner': 'ubuntu-latest', 'profile': 'host', 'image_key': 'image-host'},
        {'release': '26.04', 'arch': 'arm64', 'runner': 'ubuntu-24.04-arm', 'profile': 'host', 'image_key': 'image-host'},
        {'release': '24.04', 'arch': 'amd64', 'runner': 'ubuntu-latest', 'profile': 'agent', 'image_key': 'image-agent-2404'},
        {'release': '24.04', 'arch': 'arm64', 'runner': 'ubuntu-24.04-arm', 'profile': 'agent', 'image_key': 'image-agent-2404'},
    ),
    'linux-install': (
        {'release': '26.04', 'arch': 'amd64', 'runner': 'ubuntu-latest'},
        {'release': '26.04', 'arch': 'arm64', 'runner': 'ubuntu-24.04-arm'},
        {'release': '24.04', 'arch': 'amd64', 'runner': 'ubuntu-latest'},
        {'release': '24.04', 'arch': 'arm64', 'runner': 'ubuntu-24.04-arm'},
    ),
    'ros-deb': (
        {'distro': 'lyrical', 'arch': 'amd64', 'runner': 'ubuntu-latest'},
        {'distro': 'lyrical', 'arch': 'arm64', 'runner': 'ubuntu-24.04-arm'},
        {'distro': 'jazzy', 'arch': 'amd64', 'runner': 'ubuntu-latest'},
        {'distro': 'jazzy', 'arch': 'arm64', 'runner': 'ubuntu-24.04-arm'},
    ),
    'apt-install': (
        {'release': '26.04', 'distro': 'lyrical', 'arch': 'amd64', 'runner': 'ubuntu-latest'},
        {'release': '26.04', 'distro': 'lyrical', 'arch': 'arm64', 'runner': 'ubuntu-24.04-arm'},
        {'release': '24.04', 'distro': 'jazzy', 'arch': 'amd64', 'runner': 'ubuntu-latest'},
        {'release': '24.04', 'distro': 'jazzy', 'arch': 'arm64', 'runner': 'ubuntu-24.04-arm'},
    ),
}

# A change here selects every check: the commands or the jobs themselves moved.
SELECTS_ALL = ['.github', 'tools/validate.py', 'tools/ci.Dockerfile']

CI_IMAGE_RUNNERS = {'amd64': 'ubuntu-latest', 'arm64': 'ubuntu-24.04-arm'}


@dataclasses.dataclass(frozen=True)
class CiImage:
    key: str
    profile: str
    base: str
    stock: str
    dockerfile: str
    build_args: tuple
    arches: tuple
    jobs: tuple


CI_IMAGES = (
    CiImage('image-base', 'base', 'ubuntu-26.04', 'ubuntu:26.04', 'tools/ci.Dockerfile',
            (('RELEASE', '26.04'), ('PROFILE', 'base')), ('amd64',), ('native-tests', 'apt-repo')),
    CiImage('image-host', 'host', 'ubuntu-26.04', 'ubuntu:26.04', 'tools/ci.Dockerfile',
            (('RELEASE', '26.04'), ('PROFILE', 'host')), ('amd64', 'arm64'),
            ('host-linux-tests', 'linux-package')),
    CiImage('image-agent-2604', 'agent', 'ubuntu-26.04', 'ubuntu:26.04', 'tools/ci.Dockerfile',
            (('RELEASE', '26.04'), ('PROFILE', 'agent')), ('amd64',), ('agent',)),
    CiImage('image-agent-2404', 'agent', 'ubuntu-24.04', 'ubuntu:24.04', 'tools/ci.Dockerfile',
            (('RELEASE', '24.04'), ('PROFILE', 'agent')), ('amd64', 'arm64'), ('linux-package',)),
    CiImage('image-ros-lyrical', 'ros', 'lyrical', 'ros:lyrical', 'tools/ros.Dockerfile',
            (('DISTRO', 'lyrical'), ('PROFILE', 'ros')), ('amd64',), ('ros',)),
    CiImage('image-ros-jazzy', 'ros', 'jazzy', 'ros:jazzy', 'tools/ros.Dockerfile',
            (('DISTRO', 'jazzy'), ('PROFILE', 'ros')), ('amd64',), ('ros',)),
    CiImage('image-ros-deb-lyrical', 'ros-deb', 'lyrical', 'ros:lyrical', 'tools/ros.Dockerfile',
            (('DISTRO', 'lyrical'), ('PROFILE', 'ros-deb')), ('amd64', 'arm64'), ('ros-deb',)),
    CiImage('image-ros-deb-jazzy', 'ros-deb', 'jazzy', 'ros:jazzy', 'tools/ros.Dockerfile',
            (('DISTRO', 'jazzy'), ('PROFILE', 'ros-deb')), ('amd64', 'arm64'), ('ros-deb',)),
)


def ci_image_epoch(epoch=None):
    """Monthly UTC epoch (YYYY-MM) rotating prebuilt CI image tags for archive updates."""
    if epoch is not None:
        return epoch
    env_epoch = os.environ.get('DRIVELINK_IMAGE_EPOCH', '').strip()
    if env_epoch:
        return env_epoch
    return datetime.datetime.now(datetime.timezone.utc).strftime('%Y-%m')


def ci_image_hash(dockerfile, epoch=None):
    """Short hash of monthly epoch, tools/setup_linux.sh, and `dockerfile` (CRLF-normalized)."""
    digest = hashlib.sha256()
    digest.update(f'epoch\0{ci_image_epoch(epoch)}\0'.encode('utf-8'))
    for rel in ('tools/setup_linux.sh', dockerfile):
        data = (ROOT / rel).read_bytes().replace(b'\r\n', b'\n')
        digest.update(rel.encode('utf-8') + b'\0' + data + b'\0')
    return digest.hexdigest()[:12]


def ci_image_tag(spec, epoch=None):
    return f'{spec.profile}-{spec.base}-{ci_image_hash(spec.dockerfile, epoch=epoch)}'


def ci_image_ref(spec, owner, epoch=None):
    return f'ghcr.io/{owner.lower()}/drivelink-ci:{ci_image_tag(spec, epoch=epoch)}'


def ci_images(owner, epoch=None):
    return {spec.key: ci_image_ref(spec, owner, epoch=epoch) for spec in CI_IMAGES}


def _ghcr_fetch(url, headers, *, retries=2):
    for attempt in range(retries + 1):
        req = urllib.request.Request(url, headers=headers)
        try:
            with urllib.request.urlopen(req, timeout=15) as resp:
                return resp.status, resp.read()
        except urllib.error.HTTPError as error:
            if error.code < 500 or attempt == retries:
                return error.code, b''
        except (urllib.error.URLError, TimeoutError, OSError):
            if attempt == retries:
                return 0, b''
        time.sleep(1.0 * (attempt + 1))
    return 0, b''


def ci_image_manifest_arches(owner, tag, token=None, fetch=None):
    """Return Linux architectures published on GHCR for `<owner>/drivelink-ci:<tag>`.

    Returns an empty set only when the manifest tag is genuinely absent (HTTP 404).
    Raises GhcrError on network, auth, or malformed registry responses.
    """
    fetcher = fetch or _ghcr_fetch
    repo = f'{owner.lower()}/drivelink-ci'
    token_url = f'https://ghcr.io/token?service=ghcr.io&scope=repository:{repo}:pull'
    token_headers = {}
    if token:
        creds = base64.b64encode(f'{owner.lower()}:{token}'.encode('utf-8')).decode('ascii')
        token_headers['Authorization'] = f'Basic {creds}'
    status, body = fetcher(token_url, token_headers)
    if token and status in (401, 403):
        status, body = fetcher(token_url, {})
    if status != 200:
        raise GhcrError(f'GHCR token request failed for {repo}:{tag} (status {status})')
    try:
        bearer = json.loads(body.decode('utf-8')).get('token')
    except (UnicodeDecodeError, ValueError, AttributeError) as error:
        raise GhcrError(f'GHCR token response invalid for {repo}:{tag}: {error}') from error
    if not bearer:
        raise GhcrError(f'GHCR token response missing token for {repo}:{tag}')

    accept = ', '.join((
        'application/vnd.oci.image.index.v1+json',
        'application/vnd.docker.distribution.manifest.list.v2+json',
        'application/vnd.oci.image.manifest.v1+json',
        'application/vnd.docker.distribution.manifest.v2+json',
    ))
    status, body = fetcher(
        f'https://ghcr.io/v2/{repo}/manifests/{tag}',
        {'Authorization': f'Bearer {bearer}', 'Accept': accept},
    )
    if status == 404:
        return set()
    if status != 200:
        raise GhcrError(f'GHCR manifest lookup failed for {repo}:{tag} (status {status})')
    try:
        doc = json.loads(body.decode('utf-8'))
    except (UnicodeDecodeError, ValueError) as error:
        raise GhcrError(f'GHCR manifest JSON invalid for {repo}:{tag}: {error}') from error
    if not isinstance(doc, dict):
        raise GhcrError(f'GHCR manifest payload is not a JSON object for {repo}:{tag}')

    manifests = doc.get('manifests')
    if isinstance(manifests, list):
        arches = set()
        for entry in manifests:
            if not isinstance(entry, dict):
                continue
            plat = entry.get('platform')
            if isinstance(plat, dict) and plat.get('os') == 'linux':
                arch = plat.get('architecture')
                if arch and arch != 'unknown':
                    arches.add(arch)
        return arches

    config = doc.get('config')
    digest = config.get('digest') if isinstance(config, dict) else None
    if not digest:
        raise GhcrError(f'GHCR manifest missing config digest for {repo}:{tag}')
    status, body = fetcher(
        f'https://ghcr.io/v2/{repo}/blobs/{digest}',
        {'Authorization': f'Bearer {bearer}'},
    )
    if status != 200:
        raise GhcrError(f'GHCR config blob lookup failed for {repo}:{tag} (status {status})')
    try:
        cfg = json.loads(body.decode('utf-8'))
    except (UnicodeDecodeError, ValueError) as error:
        raise GhcrError(f'GHCR config blob JSON invalid for {repo}:{tag}: {error}') from error
    if not isinstance(cfg, dict):
        raise GhcrError(f'GHCR config blob payload is not a JSON object for {repo}:{tag}')
    if cfg.get('os') == 'linux':
        arch = cfg.get('architecture')
        if arch and arch != 'unknown':
            return {arch}
    return set()


def ci_missing_images(owner, selected_jobs=None, selected_arches=None, check_arches=None,
                      *, allow_push=False, stock=False, epoch=None):
    """Compute CI image refs and missing per-arch builds / manifests."""
    if stock:
        return {
            'images': {spec.key: spec.stock for spec in CI_IMAGES},
            'build_images': False,
            'missing_builds': {'include': []},
            'missing_manifests': [],
        }
    if check_arches is None:
        token = os.environ.get('GHCR_TOKEN') or None
        check_arches = lambda own, tag: ci_image_manifest_arches(own, tag, token=token)
    images = ci_images(owner, epoch=epoch)
    missing_builds = []
    missing_manifests = []
    for spec in CI_IMAGES:
        if selected_jobs is not None and not any(selected_jobs.get(job) for job in spec.jobs):
            continue
        needed_arches = [a for a in spec.arches if selected_arches is None or a in selected_arches]
        if not needed_arches:
            needed_arches = list(spec.arches)
        present = check_arches(owner, ci_image_tag(spec, epoch=epoch))
        if not (set(needed_arches) <= present):
            if allow_push:
                ref = images[spec.key]
                missing_manifests.append({'key': spec.key, 'ref': ref, 'arches': list(spec.arches)})
                for arch in spec.arches:
                    missing_builds.append({
                        'key': spec.key,
                        'ref': ref,
                        'arch': arch,
                        'runner': CI_IMAGE_RUNNERS[arch],
                        'dockerfile': spec.dockerfile,
                        'build_args': [f'{k}={v}' for k, v in spec.build_args],
                    })
            else:
                images[spec.key] = spec.stock
                print(f'note: {spec.key} missing for {needed_arches}; falling back to {spec.stock}',
                      file=sys.stderr, flush=True)
    return {
        'images': images,
        'build_images': bool(missing_builds),
        'missing_builds': {'include': missing_builds},
        'missing_manifests': missing_manifests,
    }


def print_ci_images(owner, jobs_json=None, check_ghcr=False, *, allow_push=False, stock=False, epoch=None):
    selected_jobs = None
    selected_arches = None
    if jobs_json:
        parsed = json.loads(jobs_json)
        if isinstance(parsed, dict) and isinstance(parsed.get('jobs'), dict):
            selected_jobs = parsed['jobs']
            if isinstance(parsed.get('arches'), list):
                selected_arches = parsed['arches']
        else:
            selected_jobs = parsed
    try:
        if stock or check_ghcr:
            payload = ci_missing_images(
                owner,
                selected_jobs=selected_jobs,
                selected_arches=selected_arches,
                allow_push=allow_push,
                stock=stock,
                epoch=epoch,
            )
        else:
            payload = {'images': ci_images(owner, epoch=epoch)}
    except GhcrError as error:
        prefix = '::error::' if GROUPS else ''
        print(f'{prefix}validate.py --ci-images: {error}', file=sys.stderr, flush=True)
        return 1
    print(json.dumps(payload, separators=(',', ':')), flush=True)
    return 0


def check_pathspec(check):
    """The git pathspecs of the files a check covers (as `fingerprint` hashes them)."""
    roots = list(check.inputs) if check.inputs is not None else ['.']
    return [*roots, *(f':(exclude){path}' for path in NOT_CODE), *([] if check.reads_docs else DOCS)]


def affected(rev):
    """(check names, job names, reason): the checks the commits since the merge
    base with `rev` touch, and the CI jobs whose own `inputs` they touch. No
    revision, a change in SELECTS_ALL, or a git error selects every check
    (fail open)."""
    everything = [c.name for c in CHECKS]
    if rev is None:
        return everything, [], 'no base revision: every check'

    def changed(*spec):
        return git('diff', '--name-only', f'{rev}...HEAD', '--', *spec).strip()
    try:
        if changed(*SELECTS_ALL):
            return everything, [], f"{' or '.join(SELECTS_ALL)} changed: every check"
        checks = [c.name for c in CHECKS if changed(*check_pathspec(c))]
        jobs = [job for job, spec in CI_JOBS.items() if spec.inputs and changed(*spec.inputs)]
        return checks, jobs, f'changes since {rev}'
    except (OSError, subprocess.CalledProcessError) as error:
        detail = getattr(error, 'stderr', b'') or b''
        detail = detail.decode('utf-8', 'replace').strip() or str(error)
        return everything, [], f'git diff failed ({detail}): every check'


def ci_jobs(checks, jobs=()):
    """{job: run} for CI_JOBS: a job runs when one of its checks is selected,
    it is in `jobs` (its own inputs changed), or a running job needs it."""
    run = {job for job, spec in CI_JOBS.items() if set(spec.checks) & set(checks)} | set(jobs)
    pending = list(run)
    while pending:
        for need in CI_JOBS[pending.pop()].needs:
            if need not in run:
                run.add(need)
                pending.append(need)
    return {job: job in run for job in CI_JOBS}


def ci_matrices(arches=CI_ARCHES):
    """{job: {'include': [cell, ...]}} for the matrix jobs filtered by `arches`."""
    wanted = set(arches)
    return {
        job: {'include': [dict(cell) for cell in cells if cell['arch'] in wanted]}
        for job, cells in CI_MATRICES.items()
    }


def print_affected(rev, full=False):
    """Print the selection for CI. `full` (the ci:full PR label) selects every
    check and job on every architecture, whatever the commits touch."""
    if full:
        checks, own, reason = [c.name for c in CHECKS], [], 'ci:full: every check'
    else:
        checks, own, reason = affected(rev)
    jobs = ci_jobs(checks, own)
    arches = list(CI_ARCHES if (rev is None or full or reason.startswith('git diff failed')) else PR_ARCHES)
    matrices = ci_matrices(arches)
    if reason.startswith('git diff failed') and GROUPS:
        print(f'::warning::validate.py --affected: {reason}', file=sys.stderr, flush=True)
    print(f"Affected checks ({reason}): {', '.join(checks) or 'none'}", file=sys.stderr)
    print(f"CI jobs to run: {', '.join(job for job, on in jobs.items() if on) or 'none'}", file=sys.stderr)
    print(f"CI architectures: {', '.join(arches)}", file=sys.stderr)
    print(json.dumps({'checks': checks, 'jobs': jobs, 'arches': arches, 'matrices': matrices},
                     separators=(',', ':')), flush=True)
    return 0


def select(mode, only, skip, windows=WINDOWS):
    """The names to run, in order, and the names left out of a full run."""
    here = [c.name for c in CHECKS if windows or not c.windows_only]
    unknown = [name for name in [*(only or []), *(skip or [])] if name not in here]
    if unknown:
        raise SystemExit(f"unknown check on this OS: {', '.join(unknown)} (have: {', '.join(here)})")
    quick = ['gen', 'hil-unit', 'native', 'aux-native', *(['host-win'] if windows else ['host-linux', 'agent'])]
    wanted = only or (quick if mode == 'quick' else here)
    chosen = [name for name in here if name in wanted and name not in (skip or [])]
    return chosen, [name for name in here if name not in chosen]


# --- Unchanged-code detection ----------------------------------------------

def git(*args):
    return subprocess.run(['git', *args], cwd=ROOT, check=True, capture_output=True).stdout


def fingerprint(check):
    """A hash of the files the check covers, or None when it can't be known.

    It hashes the files as they are on disk (tracked or new, not ignored), so
    staging or committing them does not change it.
    """
    if CI:
        return None
    try:
        listing = git('ls-files', '-z', '--cached', '--others', '--exclude-standard', '--',
                      *check_pathspec(check))
    except (OSError, subprocess.CalledProcessError):
        return None
    digest = hashlib.sha256()
    for path in sorted(set(listing.decode('utf-8', 'surrogateescape').split('\0')) - {''}):
        file = ROOT / path
        digest.update(path.encode('utf-8', 'surrogateescape') + b'\0')
        digest.update(hashlib.sha256(file.read_bytes()).digest() if file.is_file() else b'gone')
    return digest.hexdigest()


def revision():
    try:
        dirty = ' + uncommitted changes' if git('status', '--porcelain') else ''
        return git('rev-parse', '--short', 'HEAD').decode().strip() + dirty
    except (OSError, subprocess.CalledProcessError):
        return 'unknown revision'


def source_snapshot():
    """Identify the invocation separately from a cached check's execution."""
    worktree = str(ROOT.resolve())
    try:
        return {'revision': git('rev-parse', 'HEAD').decode().strip(),
                'dirty': bool(git('status', '--porcelain')),
                'worktree': worktree}
    except (OSError, subprocess.CalledProcessError):
        return {'revision': None, 'dirty': None, 'worktree': worktree}


def utc_now():
    return datetime.datetime.now(datetime.timezone.utc).isoformat()


def git_common_dir():
    """Return the resolved git common directory for this repository, or None outside git."""
    try:
        raw = git('rev-parse', '--git-common-dir').decode('utf-8', 'surrogateescape').strip()
    except (OSError, subprocess.CalledProcessError):
        return None
    if not raw:
        return None
    path = Path(raw)
    if not path.is_absolute():
        path = ROOT / path
    return path.resolve()


def shared_passes_path():
    """Return the cross-worktree passes.json path, or None in CI / outside git."""
    if CI:
        return None
    common = git_common_dir()
    if common is None:
        return None
    return common / SHARED_PASSES_DIR / SHARED_PASSES_FILE


@contextlib.contextmanager
def _lock_file(lock_path, timeout=30.0):
    """Acquire an inter-thread and inter-process advisory lock on `lock_path`."""
    deadline = time.monotonic() + timeout
    if not _SHARED_PASSES_THREAD_LOCK.acquire(timeout=timeout):
        raise TimeoutError(f'Timed out waiting for thread lock on {lock_path}')
    fd = None
    locked = False
    try:
        lock_path.parent.mkdir(parents=True, exist_ok=True)
        fd = os.open(lock_path, os.O_CREAT | os.O_RDWR, 0o666)
        if os.name == 'nt':
            import msvcrt
            if os.fstat(fd).st_size == 0:
                os.write(fd, b'\n')
            while True:
                try:
                    os.lseek(fd, 0, os.SEEK_SET)
                    msvcrt.locking(fd, msvcrt.LK_NBLCK, 1)
                    locked = True
                    break
                except OSError:
                    if time.monotonic() >= deadline:
                        raise TimeoutError(f'Timed out waiting for lock {lock_path}') from None
                    time.sleep(0.02)
        else:
            import fcntl
            while True:
                try:
                    fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
                    locked = True
                    break
                except BlockingIOError:
                    if time.monotonic() >= deadline:
                        raise TimeoutError(f'Timed out waiting for lock {lock_path}') from None
                    time.sleep(0.02)
        yield
    finally:
        try:
            if locked and fd is not None:
                if os.name == 'nt':
                    import msvcrt
                    os.lseek(fd, 0, os.SEEK_SET)
                    msvcrt.locking(fd, msvcrt.LK_UNLCK, 1)
                else:
                    import fcntl
                    fcntl.flock(fd, fcntl.LOCK_UN)
        finally:
            if fd is not None:
                os.close(fd)
            _SHARED_PASSES_THREAD_LOCK.release()


def _replace_atomic(src, dst):
    """Replace `dst` with `src`, retrying briefly on transient Windows PermissionError."""
    attempts = 3 if os.name == 'nt' else 1
    for idx in range(attempts):
        try:
            os.replace(src, dst)
            return
        except PermissionError:
            if idx == attempts - 1:
                raise
            time.sleep(0.05)


def _file_sha256(path):
    """Return hex SHA-256 of `path`, or None if unreadable."""
    try:
        digest = hashlib.sha256()
        with open(path, 'rb') as stream:
            while chunk := stream.read(65536):
                digest.update(chunk)
        return digest.hexdigest()
    except OSError:
        return None


def artifacts_digest(check):
    """Return a SHA-256 hex digest of `check.artifacts_dir` files, or None if missing/empty."""
    if not check.artifacts_dir:
        return None
    directory = ROOT / check.artifacts_dir
    if not directory.is_dir():
        return None
    files = sorted(p for p in directory.glob(check.artifacts_glob) if p.is_file())
    if not files:
        return None
    digest = hashlib.sha256()
    for file in files:
        rel = file.relative_to(directory).as_posix()
        digest.update(rel.encode('utf-8', 'surrogateescape') + b'\0')
        file_hash = _file_sha256(file)
        if file_hash is None:
            return None
        digest.update(file_hash.encode('ascii') + b'\0')
    return digest.hexdigest()


def _producer_artifacts_fresh(dep_check, dep_state, dep_covered):
    """True when `dep_check`'s artifacts on disk match this worktree's recorded fingerprint."""
    if not dep_check.artifacts_dir:
        return True
    if not dep_covered or not isinstance(dep_state, dict):
        return False
    if dep_state.get('artifacts_fingerprint') != dep_covered:
        return False
    expected = dep_state.get('artifacts_digest')
    if not isinstance(expected, str) or not expected:
        return False
    return artifacts_digest(dep_check) == expected


def _after_artifacts_fresh(check, state):
    """True when every artifact-producing `after` dependency is fresh in this worktree."""
    if not check.after:
        return True
    by_name = {c.name: c for c in CHECKS}
    for dep_name in check.after:
        dep_check = by_name.get(dep_name)
        if dep_check is None or not dep_check.artifacts_dir:
            continue
        dep_covered = fingerprint(dep_check)
        if not dep_covered:
            return False
        with _WORKTREE_STATE_LOCK:
            raw = state.get(dep_name)
            dep_state = dict(raw) if isinstance(raw, dict) else {}
        if not _producer_artifacts_fresh(dep_check, dep_state, dep_covered):
            return False
    return True


def _write_json_atomic(path, payload, *, prefix, indent=2):
    """Write `payload` as JSON to `path` via a same-directory temp file and os.replace."""
    path.parent.mkdir(parents=True, exist_ok=True)
    temporary = None
    try:
        with tempfile.NamedTemporaryFile(mode='w', encoding='utf-8', dir=path.parent,
                                         prefix=prefix, suffix='.tmp', delete=False) as stream:
            temporary = Path(stream.name)
            json.dump(payload, stream, indent=indent)
            stream.write('\n')
        _replace_atomic(temporary, path)
    finally:
        if temporary is not None:
            temporary.unlink(missing_ok=True)


def _parse_shared_passes(text):
    """Parse `passes.json` content, returning `{check: {fp: entry}}` or `{}` if corrupt."""
    try:
        doc = json.loads(text)
    except (ValueError, TypeError):
        return {}
    if not isinstance(doc, dict):
        return {}
    raw_passes = doc.get('passes')
    if not isinstance(raw_passes, dict):
        return {}
    parsed = {}
    for check_name, bucket in raw_passes.items():
        if not isinstance(check_name, str) or not isinstance(bucket, dict):
            continue
        clean_bucket = {
            fp: entry for fp, entry in bucket.items()
            if isinstance(fp, str) and fp and isinstance(entry, dict)
        }
        if clean_bucket:
            parsed[check_name] = clean_bucket
    return parsed


def load_shared_passes(path=None):
    """Load shared pass entries from `passes.json`, ignoring missing or corrupt files."""
    target = shared_passes_path() if path is None else path
    if target is None or not target.is_file():
        return {}
    try:
        with _lock_file(target.with_name(SHARED_PASSES_LOCK)):
            if not target.is_file():
                return {}
            text = target.read_text(encoding='utf-8')
    except (OSError, UnicodeDecodeError, TimeoutError):
        return {}
    return _parse_shared_passes(text)


def lookup_shared_pass(passes, check_name, covered):
    if not covered or not isinstance(passes, dict):
        return None
    bucket = passes.get(check_name)
    if not isinstance(bucket, dict):
        return None
    entry = bucket.get(covered)
    return entry if isinstance(entry, dict) else None


def record_shared_pass(check_name, covered, entry, path=None):
    """Persist one passed check under lock in `passes.json`."""
    target = shared_passes_path() if path is None else path
    if target is None or not covered:
        return False
    with _lock_file(target.with_name(SHARED_PASSES_LOCK)):
        passes = {}
        if target.is_file():
            try:
                passes = _parse_shared_passes(target.read_text(encoding='utf-8'))
            except (OSError, UnicodeDecodeError):
                passes = {}
        bucket = dict(passes.get(check_name) or {})
        bucket.pop(covered, None)
        bucket[covered] = entry
        while len(bucket) > SHARED_PASSES_MAX_PER_CHECK:
            bucket.pop(next(iter(bucket)))
        passes[check_name] = bucket
        _write_json_atomic(target, {'version': 1, 'passes': passes}, prefix='passes-')
    return True


def load_worktree_state(state_file):
    try:
        loaded = json.loads(state_file.read_text(encoding='utf-8'))
    except (OSError, ValueError):
        return {}
    return loaded if isinstance(loaded, dict) else {}


def _console_print(*lines, lock=None):
    with (lock or _CONSOLE_LOCK):
        for line in lines:
            print(line, flush=True)


def _write_text_atomic(path, text, *, prefix):
    """Write `text` to `path` via a same-directory temp file and os.replace."""
    path.parent.mkdir(parents=True, exist_ok=True)
    temporary = None
    try:
        with tempfile.NamedTemporaryFile(mode='w', encoding='utf-8', dir=path.parent,
                                         prefix=prefix, suffix='.tmp', delete=False) as stream:
            temporary = Path(stream.name)
            stream.write(text)
        _replace_atomic(temporary, path)
    finally:
        if temporary is not None:
            temporary.unlink(missing_ok=True)


def save_worktree_state(state_file, state):
    with _WORKTREE_STATE_LOCK:
        _write_json_atomic(state_file, state, prefix='state-', indent=1)


def format_reused_note(execution, current_worktree):
    """Describe the originating worktree and revision when a pass comes from another worktree."""
    if not isinstance(execution, dict):
        return ''
    source = execution.get('source')
    if not isinstance(source, dict):
        return ''
    origin = source.get('worktree')
    if not isinstance(origin, str) or not origin or origin == current_worktree:
        return ''
    rev = source.get('revision')
    short_rev = rev[:7] if isinstance(rev, str) and rev else 'unknown'
    dirty = '+dirty' if source.get('dirty') else ''
    label = Path(origin).name or origin
    return f'from {label} @ {short_rev}{dirty}'


def write_report(report):
    """Publish only complete reports, preserving the last one if writing fails."""
    with _REPORT_LOCK:
        _write_json_atomic(OUT / 'summary.json', report, prefix='summary-')


def write_summary_text(lines):
    with _REPORT_LOCK:
        _write_text_atomic(OUT / 'summary.txt', '\n'.join(lines) + '\n', prefix='summary-txt-')


def format_duration(seconds):
    if seconds is None:
        return '-'
    if seconds < 60:
        return f'{seconds:.1f} s'
    minutes, rem = divmod(int(round(seconds)), 60)
    return f'{seconds:.1f} s ({minutes}m {rem:02d}s)'


def format_github_summary(report):
    """Render selected checks and their step timings as a Markdown table."""
    req = report.get('request') or {}
    title = ' '.join(req['only']) if req.get('only') else req.get('mode', 'quick')
    verdict = 'PASS' if report.get('status') == 'passed' else 'FAIL'
    lines = [
        f'### Validation timings (`{title}`) — {verdict}',
        '',
        '| Check | Step | Status | Duration |',
        '|---|---|---|---:|',
    ]
    for record in report.get('checks', []):
        if record.get('status') == 'not_selected':
            continue
        status = f"{record['status']} (retried)" if record.get('compiler_crash_retried') else record['status']
        steps = record.get('steps') or []
        lines.append(
            f"| **{record['name']}** | {'*(total)*' if steps else '-'} | {status} "
            f"| {format_duration(record.get('duration_seconds'))} |"
        )
        for i, step in enumerate(steps):
            step_title = step['title'].replace('\n', ' ').replace('|', '\\|')
            step_status = 'failed' if record['status'] == 'failed' and i == len(steps) - 1 else ''
            lines.append(
                f"| | {step_title} | {step_status} | {format_duration(step.get('duration_seconds'))} |"
            )
    return '\n'.join(lines) + '\n\n'


def write_github_summary(report, path=None):
    target = path or os.environ.get('GITHUB_STEP_SUMMARY')
    if not target:
        return
    with open(target, 'a', encoding='utf-8') as stream:
        stream.write(format_github_summary(report))


# --- Running ---------------------------------------------------------------

def warning_lines(output):
    return [line for line in output.splitlines() if 'warning:' in line]


def execute(program, step, env, log, verbose, *, line_prefix='', console_lock=None):
    lines = []
    # A timed-out/crashed test can leave a descendant holding stdout. A pipe's
    # EOF then never arrives, even after CTest exits. Tail a regular file until
    # the command exits instead. Independent handles keep the writer's offset
    # untouched; O_TEMPORARY lets Windows delete it after the last child closes.
    with tempfile.NamedTemporaryFile() as output:
        reader_fd = os.open(output.name, os.O_RDONLY | getattr(os, 'O_TEMPORARY', 0)
                            | getattr(os, 'O_BINARY', 0))
        with os.fdopen(reader_fd, 'rb') as reader, \
                subprocess.Popen([program, *step.argv[1:]], cwd=step.cwd, env=env,
                                 stdin=subprocess.DEVNULL, stdout=output,
                                 stderr=subprocess.STDOUT) as process:
            pending = b''
            while True:
                exited = process.poll() is not None
                pending += reader.read()
                chunks = pending.split(b'\n')
                pending = chunks.pop()
                if exited and pending:
                    chunks.append(pending)
                for raw in chunks:
                    line = raw.decode('utf-8', 'replace').rstrip('\r')
                    lines.append(line)
                    log.write(line + '\n')
                    if verbose:
                        _console_print(f'{line_prefix}{line}', lock=console_lock)
                log.flush()
                if exited:
                    break
                time.sleep(0.05)
    log.flush()
    return process.returncode, lines


def run_step(name, step, log, verbose, *, line_prefix=None, console_lock=None):
    """Run one step. Returns True if it passed only after a compiler-crash retry."""
    env = step.env or os.environ
    program = shutil.which(step.argv[0], path=env.get('PATH'))
    if not program:
        raise Failed(f'{step.title}: {step.argv[0]} not found')
    prefix = (f'[{name}] ' if verbose and not GROUPS else '') if line_prefix is None else line_prefix
    header = f"$ {' '.join(map(str, step.argv))}   (in {step.cwd})"
    log.write(header + '\n')
    if GROUPS:
        _console_print(f'::group::{name}: {step.title}', lock=console_lock)
    if verbose:
        _console_print(f'{prefix}{header}', lock=console_lock)
    code, lines = execute(program, step, env, log, verbose,
                          line_prefix=prefix, console_lock=console_lock)
    # The Windows xtensa GCC now and then segfaults on an IDF source in a full
    # build (firmware/CLAUDE.md, "Build traps"). The build tool resumes where
    # it stopped, so run the step once more. A crash that is not random fails
    # again, and the retry is named in the result.
    crashed = code != 0 and any('internal compiler error' in line for line in lines)
    if crashed:
        log.write('Compiler crash: running this step once more\n')
        code, again = execute(program, step, env, log, verbose,
                              line_prefix=prefix, console_lock=console_lock)
        lines += again
    if GROUPS:
        _console_print('::endgroup::', lock=console_lock)
    if code != 0:
        raise Failed(f'{step.title} failed (exit {code})', '\n'.join(lines[-25:]))
    warnings = warning_lines('\n'.join(lines)) if step.warning_free else []
    if warnings:
        raise Failed(f'{step.title} has compiler warnings; the build must stay warning-free',
                     '\n'.join(warnings[:25]), warned=True)
    return crashed


CCACHE_CHECKS = frozenset({
    'native', 'aux-native', 'host-win', 'installer', 'host-linux', 'agent', 'deb',
    'ros', 'ros-jazzy', 'ros-deb', 'ros-deb-install',
    'fw-s3', 'fw-nolog', 'fw-s3-hil-app', 'aux-s3', 'fw-s3-package',
})
DOCKER_CCACHE_CHECKS = frozenset({'ros-jazzy', 'ros-deb', 'ros-deb-install'})
IDF_CCACHE_CHECKS = frozenset({'fw-s3', 'fw-nolog', 'fw-s3-hil-app', 'aux-s3', 'fw-s3-package'})


def check_ccache_status(check_name, steps):
    """Return 'on', 'off', or None for a check's executed steps."""
    if check_name not in CCACHE_CHECKS or not steps:
        return None
    if check_name in DOCKER_CCACHE_CHECKS:
        return 'off' if os.environ.get('CCACHE_DISABLE') == '1' else 'on'
    if check_name in IDF_CCACHE_CHECKS:
        env = steps[0].env or os.environ
        if env.get('CCACHE_DISABLE') == '1':
            return 'off'
        if env.get('IDF_CCACHE_ENABLE') == '1' or shutil.which('ccache', path=env.get('PATH')):
            return 'on'
        return 'off'
    for step in steps:
        env = step.env
        if env and env.get('CCACHE_DISABLE') != '1' and (
                env.get('CMAKE_CXX_COMPILER_LAUNCHER') or env.get('CMAKE_C_COMPILER_LAUNCHER')):
            return 'on'
    return 'off'


def run_check(check, steps, previous, verbose, timings=None, *,
              step_gate=None, line_prefix=None, console_lock=None):
    """Run the steps. Returns True if a step needed its compiler-crash retry."""
    if step_gate is None:
        step_gate = getattr(_STEP_RUN_CONTEXT, 'step_gate', None)
    if line_prefix is None:
        line_prefix = getattr(_STEP_RUN_CONTEXT, 'line_prefix', None)
    if console_lock is None:
        console_lock = getattr(_STEP_RUN_CONTEXT, 'console_lock', None)
    with open(OUT / f'{check.name}.log', 'w', encoding='utf-8') as log:
        if previous.get('warned') and check.build_dir and check.build_dir.is_dir():
            # Ninja would not recompile the file that warned, and the warning
            # would be gone from the next log. Build it all again instead.
            log.write(f'The last run had warnings: removing {check.build_dir}\n')
            shutil.rmtree(check.build_dir)
        retried = False
        for idx, step in enumerate(steps):
            gate = step_gate(step.kind, first=(idx == 0)) if step_gate is not None else contextlib.nullcontext()
            with gate:
                step_started_at = utc_now()
                step_started = time.monotonic()
                try:
                    if run_step(check.name, step, log, verbose,
                                line_prefix=line_prefix, console_lock=console_lock):
                        retried = True
                finally:
                    if timings is not None:
                        timings.append({
                            'title': step.title,
                            'kind': step.kind,
                            'started_at': step_started_at,
                            'finished_at': utc_now(),
                            'duration_seconds': round(time.monotonic() - step_started, 3),
                        })
        return retried


def _format_check_line(check_name, result, record, seconds):
    ccache_note = ' (ccache: off)' if record['ccache'] == 'off' else ''
    line = f'  {check_name:<11} {result}{ccache_note}' + (f'   [{seconds}]' if seconds else '')
    if result.startswith('FAIL'):
        line += f'\n              log: build/validate/{check_name}.log'
    return line


def _print_check_outcome(line, detail, *, lock=None):
    lines = [line]
    if detail:
        lines.extend('      | ' + text for text in detail.splitlines())
    _console_print(*lines, lock=lock)


def _execute_check_item(item, records, report, state, state_file, passes_file, shared_passes,
                        verbose, concurrency):
    check, steps, covered, _, _, _ = item
    record = records[check.name]
    record['input_fingerprint'] = covered
    record['concurrency'] = concurrency
    detail = ''
    started = time.monotonic()
    exec_source = dict(report['source']) if isinstance(report.get('source'), dict) else {}
    exec_source.setdefault('worktree', str(ROOT.resolve()))
    execution = {'source': exec_source, 'started_at': utc_now(), 'finished_at': None}
    with _WORKTREE_STATE_LOCK:
        raw_prev = state.get(check.name)
        previous = dict(raw_prev) if isinstance(raw_prev, dict) else {}
    state_entry = {
        'warned': False,
        'build_dir': str(check.build_dir) if check.build_dir else None,
    }
    step_timings = []
    retried = False
    try:
        retried = run_check(check, steps, previous, verbose, step_timings)
        result = 'pass (after one retry of a compiler crash)' if retried else 'pass'
        record['status'] = 'passed'
        record['compiler_crash_retried'] = retried
    except Failed as failure:
        result, detail = f'FAIL: {failure}', failure.detail
        state_entry['warned'] = bool(failure.warned)
        record['status'] = 'failed'
        record['failure_reason'] = str(failure)
        record['diagnostic_excerpt'] = failure.detail or None
        if GROUPS:
            _console_print(f'::error::{check.name}: {failure}')
    except Exception as error:
        reason = f'internal error: {error}'
        result, detail = f'FAIL: {reason}', ''
        record['status'] = 'failed'
        record['failure_reason'] = reason
        record['diagnostic_excerpt'] = None
        if GROUPS:
            _console_print(f'::error::{check.name}: {reason}')
    elapsed = time.monotonic() - started
    seconds = f'{elapsed:.0f} s'
    execution['finished_at'] = utc_now()
    record['duration_seconds'] = round(elapsed, 3)
    record['steps'] = step_timings
    record['execution'] = execution
    record['ccache'] = check_ccache_status(check.name, steps)
    log_sha256 = None
    if (OUT / f'{check.name}.log').is_file():
        log_file = (OUT / f'{check.name}.log').resolve()
        record['log_path'] = str(log_file)
        log_sha256 = _file_sha256(log_file)
    if record['status'] == 'passed' and covered:
        if check.artifacts_dir:
            digest = artifacts_digest(check)
            if digest is not None:
                state_entry['artifacts_fingerprint'] = covered
                state_entry['artifacts_digest'] = digest
        pass_entry = {
            'execution': execution,
            'compiler_crash_retried': retried,
            'log_path': record['log_path'],
            'log_sha256': log_sha256,
        }
        if passes_file is not None:
            if _after_artifacts_fresh(check, state):
                try:
                    record_shared_pass(check.name, covered, pass_entry, path=passes_file)
                    with _SHARED_PASSES_THREAD_LOCK:
                        shared_passes.setdefault(check.name, {})[covered] = pass_entry
                except (OSError, TimeoutError) as error:
                    _console_print(f'  warning: could not record shared pass for {check.name}: {error}')
            else:
                _console_print(
                    f'  note: not sharing {check.name} pass (stale or missing upstream artifacts in this worktree)')
        else:
            state_entry.update({'result': 'pass', 'fingerprint': covered, **pass_entry})
    try:
        with _WORKTREE_STATE_LOCK:
            state[check.name] = state_entry
            snapshot = dict(state)
            save_worktree_state(state_file, snapshot)
    except OSError as error:
        _console_print(f'  warning: could not save worktree state for {check.name}: {error}')
    line = _format_check_line(check.name, result, record, seconds)
    return line, detail, record['status'] == 'passed'


class _CheckStepGate:
    """Coordinate step build/test slots for one check, using a pre-reserved first slot."""

    def __init__(self, cond, can_acquire, reserve, release, first_kind, on_fail=None):
        self._cond = cond
        self._can_acquire = can_acquire
        self._reserve = reserve
        self._release = release
        self._first_unused = first_kind
        self._on_fail = on_fail

    @contextlib.contextmanager
    def __call__(self, kind, *, first=False):
        with self._cond:
            if first and self._first_unused is not None:
                self._first_unused = None
            else:
                while not self._can_acquire(kind):
                    self._cond.wait()
                self._reserve(kind)
        try:
            yield
        except BaseException:
            with self._cond:
                if self._on_fail is not None:
                    self._on_fail()
                self._release(kind)
            raise
        else:
            with self._cond:
                self._release(kind)

    def release_unused(self, *, mark_failed=False):
        with self._cond:
            if mark_failed and self._on_fail is not None:
                self._on_fail()
            if self._first_unused is not None:
                kind = self._first_unused
                self._first_unused = None
                self._release(kind)


def _apply_static_item(item, records, report):
    check, _, covered, result, reused_entry, from_shared = item
    record = records[check.name]
    record['input_fingerprint'] = covered
    seconds = ''
    if result == 'reused':
        record['status'] = 'reused'
        execution = reused_entry.get('execution')
        record['execution'] = execution if isinstance(execution, dict) else None
        retried = reused_entry.get('compiler_crash_retried')
        record['compiler_crash_retried'] = retried if isinstance(retried, bool) else None
        candidate = None
        if from_shared:
            raw_candidate = reused_entry.get('log_path')
            if isinstance(raw_candidate, str) and raw_candidate and Path(raw_candidate).is_file():
                candidate = raw_candidate
        else:
            local_log = OUT / f'{check.name}.log'
            if local_log.is_file():
                candidate = str(local_log.resolve())
        if candidate is not None:
            expected_sha = reused_entry.get('log_sha256')
            if not isinstance(expected_sha, str) or not expected_sha or _file_sha256(Path(candidate)) == expected_sha:
                record['log_path'] = candidate
        result = 'pass (unchanged)'
        current_wt = (report['source'].get('worktree')
                      if isinstance(report.get('source'), dict) else None) or str(ROOT.resolve())
        seconds = format_reused_note(record['execution'], current_wt)
    elif result and result.startswith('UNAVAILABLE'):
        record['status'] = 'unavailable'
        record['failure_reason'] = result.partition(': ')[2]
    line = _format_check_line(check.name, result, record, seconds)
    return line, record['status'] == 'reused'


def _effective_locks(check):
    """Return lock names for `check`, adding `win-deps` when sharing DRIVELINK_DEPS_CACHE."""
    locks = set(check.locks)
    if WINDOWS and os.environ.get('DRIVELINK_DEPS_CACHE') and check.name in ('host-win', 'installer'):
        locks.add('win-deps')
    return locks


def _run_scheduled(work, records, report, state, state_file, passes_file, shared_passes,
                   verbose, fail_fast, concurrency, max_builds):
    """Run selected checks under `concurrency` (`builds` or `full`), returning summary lines in `CHECKS` order."""
    summary_lines = {}
    selected_names = {check.name for check, *_ in work}
    cond = threading.Condition()
    active_locks = set()
    active_builds = 0
    test_active = False
    done = set()
    failed = False
    running = 0
    pending_indexed = []
    first_unavailable_idx = None

    for idx, item in enumerate(work):
        check, _, covered, result, _, _ = item
        if result is None:
            pending_indexed.append((idx, item))
            continue
        line, ok = _apply_static_item(item, records, report)
        if not ok and first_unavailable_idx is None:
            first_unavailable_idx = idx
        summary_lines[check.name] = line
        _print_check_outcome(line, '')
        done.add(check.name)

    pending = []
    for idx, item in pending_indexed:
        if fail_fast and first_unavailable_idx is not None and idx > first_unavailable_idx:
            check, _, covered, *_ = item
            record = records[check.name]
            record['input_fingerprint'] = covered
            record['status'] = 'skipped_after_failure'
            line = _format_check_line(check.name, 'not run (--fail-fast)', record, '')
            summary_lines[check.name] = line
            _print_check_outcome(line, '')
            done.add(check.name)
        else:
            pending.append(item)

    def can_acquire(kind):
        if kind == 'build':
            return active_builds < max_builds
        return (not test_active) if concurrency == 'builds' else True

    def reserve(kind):
        nonlocal active_builds, test_active
        if kind == 'build':
            active_builds += 1
        elif concurrency == 'builds':
            test_active = True

    def release(kind):
        nonlocal active_builds, test_active
        if kind == 'build':
            active_builds -= 1
        elif concurrency == 'builds':
            test_active = False
        cond.notify_all()

    def mark_failed():
        nonlocal failed
        failed = True

    threads = []
    line_prefix_tpl = '[{name}] ' if (verbose and not GROUPS) else ''

    def worker(item, gate):
        nonlocal running, failed
        check = item[0]
        _STEP_RUN_CONTEXT.step_gate = gate
        _STEP_RUN_CONTEXT.line_prefix = line_prefix_tpl.format(name=check.name)
        _STEP_RUN_CONTEXT.console_lock = _CONSOLE_LOCK
        passed = False
        try:
            line, detail, passed = _execute_check_item(
                item, records, report, state, state_file, passes_file, shared_passes,
                verbose, concurrency,
            )
            summary_lines[check.name] = line
            _print_check_outcome(line, detail)
        except BaseException as error:
            if check.name not in summary_lines:
                reason = f'internal error: {error}'
                records[check.name]['status'] = 'failed'
                records[check.name]['failure_reason'] = reason
                line = _format_check_line(check.name, f'FAIL: {reason}', records[check.name], '')
                summary_lines[check.name] = line
                _print_check_outcome(line, '')
            if isinstance(error, (KeyboardInterrupt, SystemExit)):
                raise
        finally:
            for attr in ('step_gate', 'line_prefix', 'console_lock'):
                if hasattr(_STEP_RUN_CONTEXT, attr):
                    delattr(_STEP_RUN_CONTEXT, attr)
            gate.release_unused(mark_failed=not passed)
            with cond:
                active_locks.difference_update(_effective_locks(check))
                done.add(check.name)
                if not passed:
                    failed = True
                running -= 1
                cond.notify_all()

    with cond:
        while pending or running > 0:
            if fail_fast and failed and pending:
                for item in pending:
                    check, _, covered, *_ = item
                    record = records[check.name]
                    record['input_fingerprint'] = covered
                    record['status'] = 'skipped_after_failure'
                    line = _format_check_line(check.name, 'not run (--fail-fast)', record, '')
                    summary_lines[check.name] = line
                    _print_check_outcome(line, '')
                    done.add(check.name)
                pending.clear()
                continue
            dispatched = False
            remaining = []
            for item in pending:
                check, steps, *_ = item
                check_locks = _effective_locks(check)
                deps_ready = all(dep in done for dep in check.after if dep in selected_names)
                locks_free = not (check_locks & active_locks)
                first_kind = steps[0].kind if steps else None
                slot_ready = True if first_kind is None else can_acquire(first_kind)
                if not (fail_fast and failed) and deps_ready and locks_free and slot_ready:
                    active_locks.update(check_locks)
                    if first_kind is not None:
                        reserve(first_kind)
                    running += 1
                    dispatched = True
                    gate = _CheckStepGate(cond, can_acquire, reserve, release, first_kind,
                                          on_fail=mark_failed)
                    _console_print(f'  {check.name:<11} running...')
                    thread = threading.Thread(target=worker, args=(item, gate),
                                              name=f'validate-{check.name}')
                    threads.append(thread)
                    thread.start()
                else:
                    remaining.append(item)
            pending = remaining
            if not dispatched:
                if running == 0 and pending:
                    stuck = ', '.join(item[0].name for item in pending)
                    raise RuntimeError(f'deadlocked check dependencies: {stuck}')
                if running > 0:
                    cond.wait()

    for thread in threads:
        thread.join()

    return [summary_lines[check.name] for check, *_ in work]


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.split('\n\n')[0])
    parser.add_argument('mode', nargs='?', choices=['quick', 'full'], default='quick')
    parser.add_argument('--only', nargs='+', metavar='CHECK', help='run just these checks')
    parser.add_argument('--skip', nargs='+', metavar='CHECK', help='leave these checks out')
    parser.add_argument('--force', action='store_true', help='also run checks whose code is unchanged')
    parser.add_argument('--fail-fast', action='store_true', help='stop at the first failure')
    parser.add_argument('--jobs', type=int, default=os.cpu_count() or 4,
                        help='compile jobs for the CMake builds (default: all CPUs)')
    parser.add_argument('--concurrency', choices=CONCURRENCY_LEVELS, default=None,
                        help='check scheduling level: serial, builds (default locally), or full')
    parser.add_argument('--max-builds', type=int, default=DEFAULT_MAX_BUILDS, metavar='N',
                        help=f'concurrent build steps under builds/full concurrency (default: {DEFAULT_MAX_BUILDS})')
    parser.add_argument('-v', '--verbose', action='store_true', help='show the command output')
    parser.add_argument('--list', action='store_true', help='list the checks and exit')
    parser.add_argument('--deps-key', action='store_true',
                        help='print the FetchContent cache key and exit')
    parser.add_argument('--affected', nargs='?', const='', metavar='REV',
                        help='print (JSON) the checks, CI jobs, and matrices the commits since the merge '
                             'base with REV touch, and exit; without REV, all of them')
    parser.add_argument('--full', action='store_true',
                        help='with --affected, select every check and CI job on every architecture '
                             '(the ci:full PR label)')
    parser.add_argument('--ci-images', action='store_true',
                        help='print prebuilt CI image refs (and missing GHCR builds with --check-ghcr) and exit')
    parser.add_argument('--owner', default='drivelinkorg',
                        help='repository owner for ghcr.io/<owner>/drivelink-ci tags')
    parser.add_argument('--jobs-json', default=None,
                        help='JSON from --affected (or jobs mapping) to scope --check-ghcr')
    parser.add_argument('--check-ghcr', action='store_true',
                        help='with --ci-images, query GHCR for missing image tags/architectures')
    parser.add_argument('--allow-push', action='store_true',
                        help='with --ci-images --check-ghcr, emit build/manifest matrices for missing tags')
    parser.add_argument('--stock', action='store_true',
                        help='with --ci-images, emit stock ubuntu:/ros: image refs without querying GHCR')
    parser.add_argument('--image-epoch', default=None, metavar='YYYY-MM',
                        help='override the monthly UTC epoch used in prebuilt CI image tags')
    args = parser.parse_args(argv)
    if args.max_builds < 1:
        parser.error('--max-builds must be at least 1')
    sys.stdout.reconfigure(errors='replace')

    if args.affected is not None:
        return print_affected(args.affected or None, full=args.full)

    if args.ci_images:
        return print_ci_images(
            args.owner,
            jobs_json=args.jobs_json,
            check_ghcr=args.check_ghcr,
            allow_push=args.allow_push,
            stock=args.stock,
            epoch=args.image_epoch,
        )

    if args.deps_key:
        print(deps_cache_key())
        return 0

    if args.list:
        for check in CHECKS:
            print(f"{check.name:<11} {check.about}{' (Windows only)' if check.windows_only else ''}")
        return 0
    chosen, left_out = select(args.mode, args.only, args.skip)
    concurrency = args.concurrency or default_concurrency()
    report = {
        'schema_version': 1,
        'started_at': utc_now(),
        'finished_at': None,
        'concurrency': concurrency,
        'source': source_snapshot(),
        'request': {'mode': args.mode, 'only': args.only, 'skip': args.skip,
                    'force': args.force, 'fail_fast': args.fail_fast,
                    'concurrency': concurrency, 'max_builds': args.max_builds},
        'status': None,
        'full_gate_passed': False,
        'hardware_status': 'not_run',
        'omitted_checks': left_out,
        'checks': [],
    }
    records = {}
    for check in CHECKS:
        if check.windows_only and not WINDOWS:
            continue
        record = {'name': check.name, 'status': 'not_selected',
                  'input_fingerprint': None, 'duration_seconds': None,
                  'steps': None, 'log_path': None, 'failure_reason': None,
                  'diagnostic_excerpt': None, 'execution': None,
                  'compiler_crash_retried': None, 'ccache': None,
                  'concurrency': None}
        records[check.name] = record
        report['checks'].append(record)
    verbose = args.verbose or GROUPS
    OUT.mkdir(parents=True, exist_ok=True)
    state_file = OUT / 'state.json'
    state = load_worktree_state(state_file)
    passes_file = shared_passes_path()
    shared_passes = load_shared_passes(passes_file)

    # Decide every check's plan first, so missing tools are all reported at
    # once and not after ten minutes of other checks.
    work = []
    for check in (c for c in CHECKS if c.name in chosen):
        covered = fingerprint(check)
        previous = state.get(check.name) if isinstance(state.get(check.name), dict) else {}
        if not args.force and covered:
            hit = lookup_shared_pass(shared_passes, check.name, covered)
            if hit is not None:
                work.append((check, None, covered, 'reused', hit, True))
                continue
            if previous.get('result') == 'pass' and previous.get('fingerprint') == covered:
                work.append((check, None, covered, 'reused', previous, False))
                continue
        try:
            work.append((check, check.plan(str(args.jobs)), covered, None, None, False))
        except Unavailable as missing:
            work.append((check, None, covered, f'UNAVAILABLE: {missing}', None, False))

    # Reused upstream dependencies from another worktree (or with missing/stale
    # local artifacts) must run in this worktree before a to-run consumer check.
    current_wt = (report['source'].get('worktree')
                  if isinstance(report.get('source'), dict) else None) or str(ROOT.resolve())
    work_index = {item[0].name: idx for idx, item in enumerate(work)}
    changed = True
    while changed:
        changed = False
        for check, _, _, result, _, _ in list(work):
            if result is not None:
                continue
            for dep_name in check.after:
                dep_idx = work_index.get(dep_name)
                if dep_idx is None:
                    continue
                dep_check, _, dep_covered, dep_result, dep_entry, dep_shared = work[dep_idx]
                if dep_result != 'reused':
                    continue
                dep_exec = dep_entry.get('execution') if isinstance(dep_entry, dict) else None
                dep_src = dep_exec.get('source') if isinstance(dep_exec, dict) else None
                dep_wt = dep_src.get('worktree') if isinstance(dep_src, dict) else None
                same_worktree = (not dep_shared) or (dep_wt == current_wt)
                dep_state = state.get(dep_name) if isinstance(state.get(dep_name), dict) else {}
                artifacts_ok = (not dep_check.artifacts_dir) or _producer_artifacts_fresh(
                    dep_check, dep_state, dep_covered)
                if same_worktree and artifacts_ok:
                    continue
                try:
                    work[dep_idx] = (dep_check, dep_check.plan(str(args.jobs)), dep_covered, None, None, False)
                except Unavailable as missing:
                    work[dep_idx] = (dep_check, None, dep_covered, f'UNAVAILABLE: {missing}', None, False)
                changed = True

    title = ' '.join(args.only) if args.only else args.mode
    summary = [f"DriveLink validation ({title}) at {revision()}, {time.strftime('%Y-%m-%d %H:%M')}"]
    print(summary[0], flush=True)
    for check, _, _, result, _, _ in work:
        if result and result.startswith('UNAVAILABLE'):
            print(f"  {check.name} cannot run here ({result.partition(': ')[2]})", flush=True)
    if concurrency == 'serial':
        failed = False
        for item in work:
            check, _, covered, result, _, _ = item
            record = records[check.name]
            record['input_fingerprint'] = covered
            detail = ''
            if result is None and failed and args.fail_fast:
                line = _format_check_line(check.name, 'not run (--fail-fast)', record, '')
                record['status'] = 'skipped_after_failure'
                ok = False
            elif result is None:
                print(f'  {check.name:<11} running...', flush=True)
                line, detail, ok = _execute_check_item(
                    item, records, report, state, state_file, passes_file, shared_passes,
                    verbose, concurrency,
                )
            else:
                line, ok = _apply_static_item(item, records, report)
            if not ok:
                failed = True
            summary.append(line)
            _print_check_outcome(line, detail)
    else:
        summary.extend(_run_scheduled(
            work, records, report, state, state_file, passes_file, shared_passes,
            verbose, args.fail_fast, concurrency, args.max_builds,
        ))
    bad = sum(1 for check, *_ in work if records[check.name]['status'] not in ('passed', 'reused'))

    if left_out:
        summary.append(f"  not selected: {', '.join(left_out)}")
    summary.append('  hardware: not run (this script never flashes a board or opens a port)')
    verdict = f'FAIL ({bad} of {len(work)} checks)' if bad else 'PASS'
    if not bad and left_out:
        verdict += f' for {len(work)} of {len(work) + len(left_out)} checks; not the full gate'
    summary.append(f'Result: {verdict}')
    print('\n'.join(summary[-3:] if left_out else summary[-2:]), flush=True)
    write_summary_text(summary)
    report['finished_at'] = utc_now()
    report['status'] = 'failed' if bad else 'passed'
    report['full_gate_passed'] = args.mode == 'full' and not left_out and not bad
    write_report(report)
    if GROUPS:
        write_github_summary(report)
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
