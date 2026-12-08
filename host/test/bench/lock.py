"""Cross-platform bench lock with stale-PID recovery."""
from __future__ import annotations

from contextlib import contextmanager
import ctypes
from dataclasses import asdict, dataclass
import datetime
import json
import os
from pathlib import Path
import socket
import subprocess
import sys
import time
import uuid

from .evidence import write_json

DEFAULT_LOCK_PATH = Path('build/hil/bench.lock')
LOCK_ENV = 'DRIVELINK_BENCH_LOCK'
OWNER_ENV = 'DRIVELINK_HIL_OWNER'
ROOT = Path(__file__).resolve().parents[3]


def bench_lock_path(override=None):
    configured = override or os.environ.get(LOCK_ENV)
    if configured:
        path = Path(configured)
        if not path.is_absolute():
            raise ValueError(f'{LOCK_ENV} / --lock-path requires an absolute path')
        return path.resolve()
    tree = subprocess.run(['git', '-C', str(ROOT), 'worktree', 'list', '--porcelain', '-z'],
                          capture_output=True, check=True, timeout=10).stdout
    first = tree.split(b'\0', 1)[0].decode('utf-8')
    if not first.startswith('worktree '):
        raise ValueError('cannot resolve the primary Git worktree')
    return Path(first.removeprefix('worktree ')) / DEFAULT_LOCK_PATH


def recovery_path(path):
    return path.with_name('bench-recovery.json')


def require_recovered(path):
    record = recovery_path(path)
    if record.exists():
        raise RuntimeError(f'unresolved bench recovery: {record}; follow the recovery instructions in it')

_PROCESS_QUERY_LIMITED_INFORMATION = 0x1000
_STILL_ACTIVE = 259
_ERROR_ACCESS_DENIED = 5
_ERROR_INVALID_PARAMETER = 87


@dataclass(frozen=True)
class LockInfo:
    pid: int
    host: str
    command: str
    started: str
    token: str = ''
    platform: str = ''

    def to_dict(self) -> dict:
        return asdict(self)

    @classmethod
    def from_dict(cls, data: dict) -> LockInfo:
        pid = data.get('pid')
        host = data.get('host')
        command = data.get('command')
        started = data.get('started')
        if (
            isinstance(pid, bool)
            or not isinstance(pid, int)
            or not isinstance(host, str)
            or not isinstance(command, str)
            or not isinstance(started, str)
        ):
            raise ValueError(f'malformed bench lock payload: {data!r}')
        token, platform = data.get('token', ''), data.get('platform', '')
        if not isinstance(token, str) or not isinstance(platform, str):
            raise ValueError(f'malformed bench lock payload: {data!r}')
        return cls(pid, host, command, started, token, platform)


class BenchLockError(RuntimeError):
    """Raised when the bench lock is held by another active process or host."""

    def __init__(self, path: Path, owner: LockInfo | None, message: str):
        self.path = path
        self.owner = owner
        super().__init__(message)


def _pid_alive(pid: int) -> bool:
    """Return True if a local OS process with `pid` appears to be running."""
    if pid <= 0:
        return False
    if os.name == 'nt':
        kernel32 = ctypes.WinDLL('kernel32', use_last_error=True)
        kernel32.OpenProcess.restype = ctypes.c_void_p
        kernel32.OpenProcess.argtypes = [ctypes.c_uint32, ctypes.c_int, ctypes.c_uint32]
        kernel32.GetExitCodeProcess.argtypes = [ctypes.c_void_p, ctypes.POINTER(ctypes.c_uint32)]
        kernel32.CloseHandle.argtypes = [ctypes.c_void_p]
        handle = kernel32.OpenProcess(_PROCESS_QUERY_LIMITED_INFORMATION, 0, pid)
        if not handle:
            err = ctypes.get_last_error()
            if err == _ERROR_ACCESS_DENIED:
                return True
            if err == _ERROR_INVALID_PARAMETER:
                return False
            return True
        try:
            code = ctypes.c_uint32(0)
            if not kernel32.GetExitCodeProcess(handle, ctypes.byref(code)):
                return True
            return code.value == _STILL_ACTIVE
        finally:
            kernel32.CloseHandle(handle)
    try:
        os.kill(pid, 0)
    except ProcessLookupError:
        return False
    except PermissionError:
        return True
    except OSError:
        return False
    return True


def read_lock(path: Path | str = DEFAULT_LOCK_PATH) -> LockInfo | None:
    """Read the lock file if present, returning None if absent."""
    lock_path = Path(path)
    try:
        raw = lock_path.read_text(encoding='utf-8')
    except FileNotFoundError:
        return None
    try:
        data = json.loads(raw)
    except json.JSONDecodeError as exc:
        raise ValueError(f'corrupt bench lock {lock_path}: {exc}') from exc
    if not isinstance(data, dict):
        raise ValueError(f'corrupt bench lock {lock_path}: expected JSON object')
    return LockInfo.from_dict(data)


@contextmanager
def _guard(path):
    """Serialize owner-record changes, including stale takeover and manual unlock."""
    path.parent.mkdir(parents=True, exist_ok=True)
    with path.with_suffix('.guard').open('a+b') as stream:
        if os.name == 'nt':
            import msvcrt

            deadline = time.monotonic() + 5
            while True:
                stream.seek(0)
                try:
                    msvcrt.locking(stream.fileno(), msvcrt.LK_NBLCK, 1)
                    break
                except OSError:
                    if time.monotonic() >= deadline:
                        raise
                    time.sleep(.05)
        else:
            import fcntl

            fcntl.flock(stream, fcntl.LOCK_EX)
        yield


def delegated_owner(path):
    """Return the live runner that handed this process its private lock token.

    The token reaches only the runner's child processes. The owner PID is not
    compared with the parent PID: a Windows venv `python.exe` is a launcher
    that starts the real interpreter as its own child.
    """
    owner = read_lock(path)
    if (not owner or not owner.token or owner.token != os.environ.get(OWNER_ENV)
            or owner.host != socket.gethostname() or owner.platform != sys.platform
            or not _pid_alive(owner.pid)):
        raise BenchLockError(path, owner, 'requires the live bench lock owned by the parent runner')
    return owner


def require_bench_access(path=None):
    """Refuse bench I/O while another process owns the bench or a recovery is pending.

    Allowed: no owner, a stale owner without a pending recovery, this process
    (direct pytest), or a holder of the owner's token (runner children and
    `wsl_serial.py run`). Nothing is acquired.
    """
    path = bench_lock_path(path)
    owner = read_lock(path)
    if owner is not None:
        if owner.token and owner.token == os.environ.get(OWNER_ENV):
            return owner
        mine = (owner.pid == os.getpid() and owner.host == socket.gethostname()
                and owner.platform in ('', sys.platform))
        if mine:
            return owner
        if not BenchLock(path)._stale(owner):
            raise BenchLock(path)._busy(owner)
    require_recovered(path)
    return None


class BenchLock:
    """Exclusive bench lock with a durable owner record."""

    def __init__(self, path=None, *, command=None, pid_alive=None):
        self.path = Path(path) if path is not None else bench_lock_path()
        self._command = command or ' '.join(sys.argv)
        self._pid_alive = pid_alive or _pid_alive
        self._host = socket.gethostname()
        self.info = None
        self.stale_takeover = None

    def _stale(self, owner):
        return (owner.host == self._host and owner.pid > 0
                and owner.platform in ('', sys.platform) and not self._pid_alive(owner.pid))

    def _busy(self, owner):
        return BenchLockError(
            self.path, owner,
            f'bench lock {self.path} held by pid {owner.pid} on {owner.host} '
            f'({owner.command}, started {owner.started})',
        )

    def clear_stale(self):
        with _guard(self.path):
            owner = read_lock(self.path)
            if owner is not None:
                if not self._stale(owner):
                    raise self._busy(owner)
                self.path.unlink()
            return owner

    def acquire(self):
        info = LockInfo(os.getpid(), self._host, self._command,
                        datetime.datetime.now(datetime.timezone.utc).isoformat(),
                        uuid.uuid4().hex, sys.platform)
        with _guard(self.path):
            try:
                owner = read_lock(self.path)
            except ValueError as exc:
                raise BenchLockError(self.path, None, str(exc)) from exc
            if owner is not None:
                if not self._stale(owner):
                    raise self._busy(owner)
                self.stale_takeover = {'reason': 'stale_pid', 'previous': owner.to_dict()}
                write_json(self.path, info.to_dict())
            else:
                try:
                    with self.path.open('x', encoding='utf-8') as stream:
                        json.dump(info.to_dict(), stream)
                        stream.flush()
                        os.fsync(stream.fileno())
                except FileExistsError as exc:
                    raise BenchLockError(self.path, None, 'bench lock was acquired concurrently') from exc
            self.info = info
        return info

    def release(self):
        if self.info is not None:
            with _guard(self.path):
                if read_lock(self.path) == self.info:
                    self.path.unlink()
            self.info = None

    def __enter__(self):
        self.acquire()
        return self

    def __exit__(self, *_exc):
        self.release()
