#!/usr/bin/env python3
"""Download and verify DriveLink's pinned Windows development tools.

    python tools/setup_windows.py ccache [--check] [--force] [--dir DIR]
    python tools/setup_windows.py arm [--check] [--force] [--dir DIR]

Standard library only. Constants for the pinned releases live in
tools/validation/config.py.
"""
import argparse
import hashlib
from pathlib import Path
import shutil
import subprocess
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


def _install_pinned_zip(
    dest,
    *,
    tool_name,
    version,
    exe_rel,
    default_dir_fn,
    url,
    expected_sha256,
    check=False,
    force=False,
    urlopen=urllib.request.urlopen,
    timeout=120,
    verify_exe=None,
):
    """Verify or install a pinned Windows tool archive into dest."""
    target_dir = Path(dest) if dest is not None else default_dir_fn()
    if target_dir is None:
        raise SetupError('LOCALAPPDATA is not set; pass --dir explicitly')
    exe = target_dir / exe_rel
    if check:
        if not exe.is_file():
            raise SetupError(
                f'{tool_name} {version} not installed at {exe}; '
                f'run: python tools/setup_windows.py {tool_name}'
            )
        if verify_exe is not None:
            verify_exe(exe)
        return exe
    if exe.is_file() and not force:
        if verify_exe is not None:
            verify_exe(exe)
        print(f'setup_windows: {tool_name} {version} already installed at {exe}')
        return exe

    parent = target_dir.parent
    parent.mkdir(parents=True, exist_ok=True)
    zip_path = None
    staging = None
    try:
        with tempfile.NamedTemporaryFile(dir=parent, prefix=f'{tool_name}-', suffix='.zip',
                                         delete=False) as tmp:
            zip_path = Path(tmp.name)
            try:
                with urlopen(url, timeout=timeout) as response:
                    shutil.copyfileobj(response, tmp, 1024 * 1024)
            except (OSError, urllib.error.URLError) as error:
                raise SetupError(f'failed to download {url}: {error}') from error

        actual = sha256_file(zip_path)
        if actual.lower() != expected_sha256.lower():
            raise SetupError(
                f'SHA-256 mismatch for {url}: expected {expected_sha256}, got {actual}'
            )

        staging = Path(tempfile.mkdtemp(dir=parent, prefix=f'{tool_name}-stage-'))
        extract_zip_stripped(zip_path, staging)
        staged_exe = staging / exe_rel
        if not staged_exe.is_file():
            raise SetupError(f'downloaded archive did not contain {exe_rel}: {url}')
        if verify_exe is not None:
            verify_exe(staged_exe)
        if target_dir.exists():
            shutil.rmtree(target_dir)
        staging.rename(target_dir)
        staging = None
    finally:
        if zip_path is not None:
            zip_path.unlink(missing_ok=True)
        if staging is not None and staging.exists():
            shutil.rmtree(staging, ignore_errors=True)

    print(f'setup_windows: installed {tool_name} {version} at {exe}')
    return exe


def _verify_arm_gcc(exe):
    try:
        found = subprocess.run(
            [str(exe), '-dumpfullversion'],
            capture_output=True, text=True, check=True,
        ).stdout.strip()
    except (OSError, subprocess.CalledProcessError) as error:
        raise SetupError(f'cannot query Arm GCC at {exe}: {error}') from error
    if found != config.ARM_GCC_VERSION:
        raise SetupError(
            f'expected Arm GCC {config.ARM_GCC_VERSION} at {exe}, found {found!r}'
        )


def install_ccache(dest=None, *, check=False, force=False,
                   url=config.CCACHE_WIN_URL,
                   expected_sha256=config.CCACHE_WIN_SHA256,
                   urlopen=urllib.request.urlopen):
    """Verify or install the pinned Windows ccache binary into dest."""
    return _install_pinned_zip(
        dest,
        tool_name='ccache',
        version=config.CCACHE_WIN_VERSION,
        exe_rel='ccache.exe',
        default_dir_fn=toolchains.windows_ccache_dir,
        url=url,
        expected_sha256=expected_sha256,
        check=check,
        force=force,
        urlopen=urlopen,
        timeout=120,
    )


def install_arm(dest=None, *, check=False, force=False,
                url=config.ARM_WIN_URL,
                expected_sha256=config.ARM_WIN_SHA256,
                urlopen=urllib.request.urlopen,
                verify_exe=_verify_arm_gcc):
    """Verify or install the pinned Arm GNU Toolchain into dest."""
    return _install_pinned_zip(
        dest,
        tool_name='arm',
        version=config.ARM_TOOLCHAIN_VERSION,
        exe_rel='bin/arm-none-eabi-gcc.exe',
        default_dir_fn=toolchains.windows_arm_dir,
        url=url,
        expected_sha256=expected_sha256,
        check=check,
        force=force,
        urlopen=urlopen,
        timeout=300,
        verify_exe=verify_exe,
    )


def _add_tool_subparser(sub, name, help_text):
    cmd = sub.add_parser(name, help=help_text)
    cmd.add_argument('--check', action='store_true', help='verify installation without downloading')
    cmd.add_argument('--force', action='store_true', help='re-download and overwrite existing files')
    cmd.add_argument('--dir', type=Path, help='override destination directory')
    return cmd


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    sub = parser.add_subparsers(dest='tool', required=True)
    _add_tool_subparser(sub, 'ccache', 'install or verify the pinned Windows ccache')
    _add_tool_subparser(sub, 'arm', 'install or verify the pinned Windows Arm GNU Toolchain')
    args = parser.parse_args(argv)
    try:
        if args.tool == 'ccache':
            exe = install_ccache(args.dir, check=args.check, force=args.force)
            if args.check:
                print(f'setup_windows: ccache {config.CCACHE_WIN_VERSION} ok at {exe}')
        elif args.tool == 'arm':
            exe = install_arm(args.dir, check=args.check, force=args.force)
            if args.check:
                print(f'setup_windows: arm {config.ARM_TOOLCHAIN_VERSION} ok at {exe}')
    except SetupError as error:
        print(f'setup_windows: {error}', file=sys.stderr)
        return 1
    return 0


if __name__ == '__main__':
    sys.exit(main())
