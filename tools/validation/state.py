"""Git queries, fingerprinting, file locking, atomic IO, and shared/worktree state."""
import contextlib
import hashlib
import json
import os
from pathlib import Path
import subprocess
import tempfile
import threading
import time

from . import checks, config

_SHARED_PASSES_THREAD_LOCK = threading.Lock()
_WORKTREE_STATE_LOCK = threading.RLock()


def git(*args):
    return subprocess.run(['git', *args], cwd=config.ROOT, check=True, capture_output=True).stdout


def fingerprint(check):
    """A hash of the files the check covers, or None when it can't be known.

    It hashes the files as they are on disk (tracked or new, not ignored), so
    staging or committing them does not change it.
    """
    if config.CI:
        return None
    try:
        listing = git('ls-files', '-z', '--cached', '--others', '--exclude-standard', '--',
                      *checks.check_pathspec(check))
    except (OSError, subprocess.CalledProcessError):
        return None
    digest = hashlib.sha256()
    for path in sorted(set(listing.decode('utf-8', 'surrogateescape').split('\0')) - {''}):
        file = config.ROOT / path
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
    worktree = str(config.ROOT.resolve())
    try:
        return {'revision': git('rev-parse', 'HEAD').decode().strip(),
                'dirty': bool(git('status', '--porcelain')),
                'worktree': worktree}
    except (OSError, subprocess.CalledProcessError):
        return {'revision': None, 'dirty': None, 'worktree': worktree}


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
        path = config.ROOT / path
    return path.resolve()


def shared_passes_path():
    """Return the cross-worktree passes.json path, or None in CI / outside git."""
    if config.CI:
        return None
    common = git_common_dir()
    if common is None:
        return None
    return common / config.SHARED_PASSES_DIR / config.SHARED_PASSES_FILE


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
    directory = config.ROOT / check.artifacts_dir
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


def _after_artifacts_fresh(check, worktree_state):
    """True when every artifact-producing `after` dependency is fresh in this worktree."""
    if not check.after:
        return True
    by_name = {c.name: c for c in checks.CHECKS}
    for dep_name in check.after:
        dep_check = by_name.get(dep_name)
        if dep_check is None or not dep_check.artifacts_dir:
            continue
        dep_covered = fingerprint(dep_check)
        if not dep_covered:
            return False
        with _WORKTREE_STATE_LOCK:
            raw = worktree_state.get(dep_name)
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
        with _lock_file(target.with_name(config.SHARED_PASSES_LOCK)):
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
    with _lock_file(target.with_name(config.SHARED_PASSES_LOCK)):
        passes = {}
        if target.is_file():
            try:
                passes = _parse_shared_passes(target.read_text(encoding='utf-8'))
            except (OSError, UnicodeDecodeError):
                passes = {}
        bucket = dict(passes.get(check_name) or {})
        bucket.pop(covered, None)
        bucket[covered] = entry
        while len(bucket) > config.SHARED_PASSES_MAX_PER_CHECK:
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


def save_worktree_state(state_file, worktree_state):
    with _WORKTREE_STATE_LOCK:
        _write_json_atomic(state_file, worktree_state, prefix='state-', indent=1)
