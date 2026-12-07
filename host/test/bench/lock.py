"""Cross-platform bench lock with stale-PID recovery."""
from __future__ import annotations

import ctypes
from dataclasses import asdict, dataclass
import datetime
import json
import os
from pathlib import Path
import socket
import sys

DEFAULT_LOCK_PATH = Path('build/hil/bench.lock')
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
        return cls(pid=pid, host=host, command=command, started=started)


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
            return False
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


class BenchLock:
    """Exclusive bench lock stored at `build/hil/bench.lock`."""

    def __init__(
        self,
        path: Path | str = DEFAULT_LOCK_PATH,
        *,
        command: str | None = None,
        pid_alive=None,
    ):
        self.path = Path(path)
        self._command = command or ' '.join(sys.argv)
        self._pid_alive = pid_alive or _pid_alive
        self._host = socket.gethostname()
        self.info: LockInfo | None = None
        self.stale_takeover: dict | None = None

    def _create(self, info: LockInfo) -> None:
        self.path.parent.mkdir(parents=True, exist_ok=True)
        with self.path.open('x', encoding='utf-8') as stream:
            json.dump(info.to_dict(), stream, indent=2)
            stream.write('\n')
            stream.flush()
            os.fsync(stream.fileno())

    def acquire(self) -> LockInfo:
        info = LockInfo(
            pid=os.getpid(),
            host=self._host,
            command=self._command,
            started=datetime.datetime.now(datetime.timezone.utc).isoformat(),
        )
        for attempt in range(2):
            try:
                self._create(info)
                self.info = info
                return info
            except FileExistsError:
                if attempt == 1:
                    raise BenchLockError(
                        self.path,
                        None,
                        f'bench lock {self.path} was recreated concurrently during takeover',
                    ) from None
                try:
                    existing = read_lock(self.path)
                except ValueError as exc:
                    # A truncated/corrupt lock file from an interrupted writer cannot hold a live owner.
                    self.stale_takeover = {'reason': str(exc)}
                    self.path.unlink(missing_ok=True)
                    continue
                if existing is None:
                    continue
                if existing.host == self._host and not self._pid_alive(existing.pid):
                    self.stale_takeover = {
                        'reason': 'stale_pid',
                        'previous': existing.to_dict(),
                    }
                    self.path.unlink(missing_ok=True)
                    continue
                raise BenchLockError(
                    self.path,
                    existing,
                    f'bench lock {self.path} held by pid {existing.pid} on {existing.host} '
                    f'({existing.command}, started {existing.started})',
                ) from None
        raise AssertionError('unreachable')

    def release(self) -> None:
        if self.info is None:
            return
        try:
            current = read_lock(self.path)
        except ValueError:
            current = None
        if current == self.info:
            self.path.unlink(missing_ok=True)
        self.info = None

    def __enter__(self) -> BenchLock:
        self.acquire()
        return self

    def __exit__(self, *_exc) -> None:
        self.release()
