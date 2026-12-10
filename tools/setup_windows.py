#!/usr/bin/env python3
"""Download and verify DriveLink's pinned Windows development tools.

    python tools/setup_windows.py ccache [--check] [--force] [--dir DIR]

Standard library only. Constants for the pinned ccache release live in
tools/validation/config.py.
"""
import argparse
import hashlib
from pathlib import Path
import shutil
import sys
import tempfile
import urllib.error
import urllib.request
import zipfile

TOOLS = Path(__file__).resolve().parent
sys.path.insert(0, str(TOOLS))
from validation import config, toolchains  # noqa: E402


class SetupError(Exception):
    """Raised when downloading, verifying, or unpacking a Windows tool fails."""


def sha256_file(path):
    """Return the lowercase hex SHA-256 digest of a file."""
    digest = hashlib.sha256()
    with open(path, 'rb') as stream:
        for chunk in iter(lambda: stream.read(1024 * 1024), b''):
            digest.update(chunk)
    return digest.hexdigest()


def _entry_parts(info):
    raw = info.filename
    if not raw:
        return None
    if raw.startswith(('/', '\\')) or ':' in raw:
        raise SetupError(f'unsafe archive path: {raw!r}')
    if ((info.external_attr >> 16) & 0o170000) == 0o120000:
        raise SetupError(f'archive contains symlink entry: {raw!r}')
    parts = [part for part in raw.replace('\\', '/').split('/') if part and part != '.']
    if any(part == '..' for part in parts):
        raise SetupError(f'unsafe archive path: {raw!r}')
    return parts or None


def extract_zip_stripped(archive_path, dest_dir):
    """Safely extract zip entries into dest_dir, stripping a single top-level folder."""
    dest_dir = Path(dest_dir)
    with zipfile.ZipFile(archive_path) as archive:
        entries = []
        for info in archive.infolist():
            parts = _entry_parts(info)
            if parts is not None:
                entries.append((info, parts))
        if not entries:
            raise SetupError('archive is empty')
        roots = {parts[0] for _, parts in entries}
        strip_root = len(roots) == 1 and any(len(parts) > 1 for _, parts in entries)
        dest_resolved = dest_dir.resolve()
        for info, parts in entries:
            rel_parts = parts[1:] if strip_root else parts
            if not rel_parts:
                continue
            target = (dest_dir / Path(*rel_parts)).resolve()
            if not target.is_relative_to(dest_resolved):
                raise SetupError(f'archive path escapes destination: {info.filename!r}')
            if info.is_dir():
                target.mkdir(parents=True, exist_ok=True)
                continue
            target.parent.mkdir(parents=True, exist_ok=True)
            with archive.open(info, 'r') as src, open(target, 'wb') as dst:
                shutil.copyfileobj(src, dst)


def install_ccache(dest=None, *, check=False, force=False,
                   url=config.CCACHE_WIN_URL,
                   expected_sha256=config.CCACHE_WIN_SHA256,
                   urlopen=urllib.request.urlopen):
    """Verify or install the pinned Windows ccache binary into dest."""
    target_dir = Path(dest) if dest is not None else toolchains.windows_ccache_dir()
    if target_dir is None:
        raise SetupError('LOCALAPPDATA is not set; pass --dir explicitly')
    exe = target_dir / 'ccache.exe'
    if check:
        if not exe.is_file():
            raise SetupError(
                f'ccache {config.CCACHE_WIN_VERSION} not installed at {exe}; '
                'run: python tools/setup_windows.py ccache'
            )
        return exe
    if exe.is_file() and not force:
        print(f'setup_windows: ccache {config.CCACHE_WIN_VERSION} already installed at {exe}')
        return exe

    parent = target_dir.parent
    parent.mkdir(parents=True, exist_ok=True)
    zip_path = None
    staging = None
    try:
        with tempfile.NamedTemporaryFile(dir=parent, prefix='ccache-', suffix='.zip',
                                         delete=False) as tmp:
            zip_path = Path(tmp.name)
            try:
                with urlopen(url, timeout=120) as response:
                    shutil.copyfileobj(response, tmp)
            except (OSError, urllib.error.URLError) as error:
                raise SetupError(f'failed to download {url}: {error}') from error

        actual = sha256_file(zip_path)
        if actual.lower() != expected_sha256.lower():
            raise SetupError(
                f'SHA-256 mismatch for {url}: expected {expected_sha256}, got {actual}'
            )

        staging = Path(tempfile.mkdtemp(dir=parent, prefix='ccache-stage-'))
        extract_zip_stripped(zip_path, staging)
        if not (staging / 'ccache.exe').is_file():
            raise SetupError(f'downloaded archive did not contain ccache.exe: {url}')
        if target_dir.exists():
            shutil.rmtree(target_dir)
        staging.rename(target_dir)
        staging = None
    finally:
        if zip_path is not None:
            zip_path.unlink(missing_ok=True)
        if staging is not None and staging.exists():
            shutil.rmtree(staging, ignore_errors=True)

    print(f'setup_windows: installed ccache {config.CCACHE_WIN_VERSION} at {exe}')
    return exe


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    sub = parser.add_subparsers(dest='tool', required=True)
    ccache_cmd = sub.add_parser('ccache', help='install or verify the pinned Windows ccache')
    ccache_cmd.add_argument('--check', action='store_true', help='verify installation without downloading')
    ccache_cmd.add_argument('--force', action='store_true', help='re-download and overwrite existing files')
    ccache_cmd.add_argument('--dir', type=Path, help='override destination directory')
    args = parser.parse_args(argv)
    try:
        if args.tool == 'ccache':
            exe = install_ccache(args.dir, check=args.check, force=args.force)
            if args.check:
                print(f'setup_windows: ccache {config.CCACHE_WIN_VERSION} ok at {exe}')
    except SetupError as error:
        print(f'setup_windows: {error}', file=sys.stderr)
        return 1
    return 0


if __name__ == '__main__':
    sys.exit(main())
