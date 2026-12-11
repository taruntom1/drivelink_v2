"""Shared paths, constants, exceptions, dataclasses, and lightweight helpers."""
import dataclasses
import datetime
import hashlib
import os
from pathlib import Path
import sys

ROOT = Path(__file__).resolve().parents[2]
FW_S3 = 'firmware/targets/esp32s3'
FW_H723 = 'firmware/targets/stm32h723'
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

# This machine's toolchains, documented in docs/development.md and host/README.md.
# The windows-mingw preset and install_smoke.py name the same Qt compiler.
QT_TOOLS = Path('C:/Qt/Tools')
QT_DIRS = [QT_TOOLS / 'mingw1310_64/bin', QT_TOOLS / 'CMake_64/bin', QT_TOOLS / 'Ninja']
UCRT_BIN = Path('C:/msys64/ucrt64/bin')  # MSYS2 UCRT64 GCC 16.2; native tests only
IDF_DEFAULT = Path.home() / 'esp/v5.5.2/esp-idf'
IDF_PYTHON_311 = Path('C:/Espressif/tools/idf-python/3.11.2')
ISCC_DIRS = [
    Path(os.environ.get('LOCALAPPDATA', '')) / 'Programs/Inno Setup 6',
    Path('C:/Program Files (x86)/Inno Setup 6'),
]

# Pinned Windows ccache release (never taken from PATH / Strawberry).
CCACHE_WIN_VERSION = '4.14.4'
CCACHE_WIN_SHA256 = 'e3084bd3660319dd27d561edb95e33a926b11ca1617985ea50ed8a2ec24fe80e'
CCACHE_WIN_URL = (
    f'https://github.com/ccache/ccache/releases/download/'
    f'v{CCACHE_WIN_VERSION}/ccache-{CCACHE_WIN_VERSION}-windows-x86_64.zip'
)
CCACHE_LOCAL_MAXSIZE = '5G'

# Pinned Arm GNU Toolchain release (shared by stm32h723 and aux-f411).
ARM_TOOLCHAIN_VERSION = '14.3.rel1'
ARM_GCC_VERSION = '14.3.1'
ARM_BASE_URL = (
    f'https://armkeil.blob.core.windows.net/developer/Files/downloads/gnu/'
    f'{ARM_TOOLCHAIN_VERSION}/binrel'
)
ARM_WIN_URL = (
    f'{ARM_BASE_URL}/arm-gnu-toolchain-{ARM_TOOLCHAIN_VERSION}-mingw-w64-x86_64-arm-none-eabi.zip'
)
ARM_WIN_SHA256 = '864c0c8815857d68a1bbba2e5e2782255bb922845c71c97636004a3d74f60986'
ARM_LINUX_X86_64_SHA256 = '8f6903f8ceb084d9227b9ef991490413014d991874a1e34074443c2a72b14dbd'
ARM_LINUX_AARCH64_SHA256 = '2d465847eb1d05f876270494f51034de9ace9abe87a4222d079f3360240184d3'
ARM_LINUX_PREFIX = f'/opt/arm-gnu-toolchain-{ARM_TOOLCHAIN_VERSION}'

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


@dataclasses.dataclass(frozen=True)
class CiJob:
    checks: tuple
    needs: tuple = ()
    inputs: tuple = ()  # pathspecs of the job's own steps that are not validate.py checks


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


def default_concurrency():
    return 'serial' if CI else 'builds'


def utc_now():
    return datetime.datetime.now(datetime.timezone.utc).isoformat()


def python():
    return Path(sys.executable).as_posix()


def worktree_key():
    return f'{ROOT.name}-{hashlib.sha256(str(ROOT).encode()).hexdigest()[:8]}'
