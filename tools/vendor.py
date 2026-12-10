#!/usr/bin/env python3
"""Verify and fetch vendored third-party sources listed in vendor/MANIFEST.

Usage:
  python tools/vendor.py --check                  # offline manifest + SHA-256 + cleanliness check
  python tools/vendor.py fetch [name ...]         # fetch pinned files and verify SHA-256
  python tools/vendor.py verify-upstream [name ...]  # re-fetch in memory and verify manifest + disk

Needs PyYAML.
"""

from __future__ import annotations

import argparse
import hashlib
import re
import sys
import urllib.error
import urllib.parse
import urllib.request
from pathlib import Path
from typing import Any, Callable

import yaml

ROOT = Path(__file__).resolve().parents[1]
DEFAULT_MANIFEST = ROOT / "vendor" / "MANIFEST"
DEFAULT_VENDOR_DIR = ROOT / "vendor"

ALLOWED_VENDOR_ROOT_FILES = {"MANIFEST", "README.md", ".gitattributes"}
SNAKE_RE = re.compile(r"^[a-z][a-z0-9_]*$")
COMMIT_RE = re.compile(r"^[0-9a-f]{40}$")
SHA256_RE = re.compile(r"^[0-9a-f]{64}$")


class ManifestError(Exception):
    pass


class VerifyError(Exception):
    pass


def sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def _validate_rel_posix(where: str, value: Any) -> str:
    if not isinstance(value, str) or not value:
        raise ManifestError(f"{where}: must be a non-empty relative path")
    if "\\" in value or value.startswith("/") or (len(value) >= 2 and value[1] == ":"):
        raise ManifestError(f"{where}: path '{value}' must be relative POSIX")
    parts = value.split("/")
    for part in parts:
        if part in ("", ".", ".."):
            raise ManifestError(f"{where}: invalid path segment in '{value}'")
        if part.split(".", 1)[0].lower() == "aux":
            raise ManifestError(f"{where}: Windows-reserved 'aux' segment in '{value}'")
    return value


def load_manifest(path: Path) -> dict[str, Any]:
    try:
        raw = path.read_text(encoding="utf-8")
    except OSError as exc:
        raise ManifestError(f"cannot read {path}: {exc}") from exc
    try:
        doc = yaml.safe_load(raw)
    except yaml.YAMLError as exc:
        raise ManifestError(f"{path.name}: invalid YAML: {exc}") from exc
    if not isinstance(doc, dict):
        raise ManifestError(f"{path.name}: top-level must be a mapping")
    if doc.get("schema_version") != 1:
        raise ManifestError(f"{path.name}: schema_version must be 1")
    allowed_top = {"schema_version", "sources"}
    extra_top = set(doc) - allowed_top
    if extra_top:
        raise ManifestError(f"{path.name}: unknown keys: {', '.join(sorted(extra_top))}")
    sources = doc.get("sources")
    if not isinstance(sources, list):
        raise ManifestError(f"{path.name}: 'sources' must be a list")

    seen_names: set[str] = set()
    normalized_sources: list[dict[str, Any]] = []
    allowed_src_keys = {
        "name",
        "upstream",
        "ref",
        "commit",
        "license",
        "license_file",
        "raw_url_template",
        "files",
    }
    for idx, src in enumerate(sources):
        if not isinstance(src, dict):
            raise ManifestError(f"sources[{idx}]: must be a mapping")
        extra = set(src) - allowed_src_keys
        if extra:
            raise ManifestError(f"sources[{idx}]: unknown keys: {', '.join(sorted(extra))}")
        missing = allowed_src_keys - set(src)
        if missing:
            raise ManifestError(f"sources[{idx}]: missing keys: {', '.join(sorted(missing))}")

        name = src["name"]
        if not isinstance(name, str) or not SNAKE_RE.match(name) or name == "aux":
            raise ManifestError(f"sources[{idx}]: invalid source name {name!r}")
        if name in seen_names:
            raise ManifestError(f"duplicate source '{name}'")
        seen_names.add(name)
        where = f"source '{name}'"

        for field in ("upstream", "ref", "license"):
            if not isinstance(src[field], str) or not src[field].strip():
                raise ManifestError(f"{where}: '{field}' must be a non-empty string")
        if not src["upstream"].startswith("https://"):
            raise ManifestError(f"{where}: 'upstream' must use https://")
        commit = src["commit"]
        if not isinstance(commit, str) or not COMMIT_RE.match(commit):
            raise ManifestError(f"{where}: 'commit' must be a 40-char lowercase hex SHA")
        tmpl = src["raw_url_template"]
        if not isinstance(tmpl, str) or "{commit}" not in tmpl or "{src}" not in tmpl:
            raise ManifestError(f"{where}: 'raw_url_template' must contain {{commit}} and {{src}}")
        if not tmpl.startswith("https://"):
            raise ManifestError(f"{where}: 'raw_url_template' must use https://")
        license_file = _validate_rel_posix(f"{where}.license_file", src["license_file"])

        files = src["files"]
        if not isinstance(files, list) or not files:
            raise ManifestError(f"{where}: 'files' must be a non-empty list")

        seen_dst: set[str] = set()
        norm_files: list[dict[str, str]] = []
        for fidx, entry in enumerate(files):
            fwhere = f"{where}.files[{fidx}]"
            if not isinstance(entry, dict):
                raise ManifestError(f"{fwhere}: must be a mapping")
            fextra = set(entry) - {"src", "dst", "sha256"}
            fmissing = {"src", "dst", "sha256"} - set(entry)
            if fextra or fmissing:
                raise ManifestError(f"{fwhere}: must have exactly src, dst, sha256")
            fsrc = _validate_rel_posix(f"{fwhere}.src", entry["src"])
            fdst = _validate_rel_posix(f"{fwhere}.dst", entry["dst"])
            if fdst in seen_dst:
                raise ManifestError(f"{where}: duplicate dst '{fdst}'")
            seen_dst.add(fdst)
            digest = entry["sha256"]
            if not isinstance(digest, str) or not SHA256_RE.match(digest):
                raise ManifestError(f"{fwhere}: sha256 must be 64 lowercase hex chars")
            norm_files.append({"src": fsrc, "dst": fdst, "sha256": digest})

        if license_file not in seen_dst:
            raise ManifestError(f"{where}: license_file '{license_file}' must appear in files[].dst")

        normalized_sources.append(
            {
                "name": name,
                "upstream": src["upstream"],
                "ref": src["ref"],
                "commit": commit,
                "license": src["license"],
                "license_file": license_file,
                "raw_url_template": tmpl,
                "files": norm_files,
            }
        )

    return {"schema_version": 1, "sources": normalized_sources}


def check_vendor(manifest_path: Path, vendor_dir: Path) -> list[str]:
    """Return list of human-readable verification errors (empty on success)."""
    manifest = load_manifest(manifest_path)
    errors: list[str] = []

    if not vendor_dir.is_dir():
        return [f"vendor directory missing: {vendor_dir}"]

    declared_sources = {s["name"]: s for s in manifest["sources"]}
    for child in sorted(vendor_dir.iterdir()):
        if child.is_dir():
            if child.name not in declared_sources:
                errors.append(f"unlisted directory in vendor/: {child.name}")
        elif child.name not in ALLOWED_VENDOR_ROOT_FILES:
            errors.append(f"unexpected file in vendor/: {child.name}")

    for src in manifest["sources"]:
        name = src["name"]
        sdir = vendor_dir / name
        if not sdir.is_dir():
            errors.append(f"missing vendored directory: vendor/{name}")
            continue

        expected_rel: dict[str, str] = {}
        for f in src["files"]:
            expected_rel[f["dst"]] = f["sha256"]
            fpath = sdir / f["dst"]
            if not fpath.is_file():
                errors.append(f"missing vendored file: vendor/{name}/{f['dst']}")
                continue
            actual = sha256_bytes(fpath.read_bytes())
            if actual != f["sha256"]:
                errors.append(
                    f"SHA-256 mismatch for vendor/{name}/{f['dst']}: "
                    f"expected {f['sha256']}, got {actual}"
                )

        for disk_file in sorted(p for p in sdir.rglob("*") if p.is_file()):
            rel = disk_file.relative_to(sdir).as_posix()
            if rel not in expected_rel:
                errors.append(f"unlisted file in vendor/{name}/: {rel}")

    return errors


def _default_download(url: str) -> bytes:
    req = urllib.request.Request(url, headers={"User-Agent": "drivelink-vendor/1.0"})
    try:
        with urllib.request.urlopen(req, timeout=30) as resp:
            if resp.status != 200:
                raise VerifyError(f"HTTP {resp.status} fetching {url}")
            return resp.read()
    except urllib.error.URLError as exc:
        raise VerifyError(f"failed to fetch {url}: {exc}") from exc


def _select_sources(manifest: dict[str, Any], names: list[str]) -> list[dict[str, Any]]:
    if not names:
        return list(manifest["sources"])
    by_name = {s["name"]: s for s in manifest["sources"]}
    selected: list[dict[str, Any]] = []
    for name in names:
        if name not in by_name:
            raise ManifestError(f"unknown source '{name}' in manifest")
        selected.append(by_name[name])
    return selected


def _raw_url(source: dict[str, Any], src_path: str) -> str:
    quoted_src = urllib.parse.quote(src_path, safe="/")
    return source["raw_url_template"].format(commit=source["commit"], src=quoted_src)


def fetch_sources(
    manifest_path: Path,
    vendor_dir: Path,
    names: list[str],
    *,
    update_hashes: bool = False,
    downloader: Callable[[str], bytes] = _default_download,
) -> list[Path]:
    manifest = load_manifest(manifest_path)
    selected = _select_sources(manifest, names)
    written: list[Path] = []
    changed_manifest = False

    for src in selected:
        sdir = vendor_dir / src["name"]
        for entry in src["files"]:
            url = _raw_url(src, entry["src"])
            data = downloader(url)
            actual = sha256_bytes(data)
            if actual != entry["sha256"]:
                if update_hashes:
                    entry["sha256"] = actual
                    changed_manifest = True
                else:
                    raise VerifyError(
                        f"SHA-256 mismatch fetching {url}: expected {entry['sha256']}, got {actual}"
                    )
            dst_path = sdir / entry["dst"]
            dst_path.parent.mkdir(parents=True, exist_ok=True)
            dst_path.write_bytes(data)
            written.append(dst_path)

    if changed_manifest:
        text = yaml.safe_dump(manifest, sort_keys=False, default_flow_style=False, width=120)
        manifest_path.write_text(text.replace("\r\n", "\n"), encoding="utf-8", newline="\n")
    return written


def verify_upstream(
    manifest_path: Path,
    vendor_dir: Path,
    names: list[str],
    *,
    downloader: Callable[[str], bytes] = _default_download,
) -> list[str]:
    manifest = load_manifest(manifest_path)
    selected = _select_sources(manifest, names)
    errors: list[str] = []

    for src in selected:
        sdir = vendor_dir / src["name"]
        for entry in src["files"]:
            url = _raw_url(src, entry["src"])
            remote_data = downloader(url)
            remote_sha = sha256_bytes(remote_data)
            if remote_sha != entry["sha256"]:
                errors.append(
                    f"upstream mismatch for {src['name']}/{entry['src']}: "
                    f"manifest {entry['sha256']}, upstream {remote_sha}"
                )
                continue
            disk_path = sdir / entry["dst"]
            if not disk_path.is_file():
                errors.append(f"missing local file: vendor/{src['name']}/{entry['dst']}")
                continue
            disk_data = disk_path.read_bytes()
            if disk_data != remote_data:
                errors.append(
                    f"local bytes differ from upstream for vendor/{src['name']}/{entry['dst']}"
                )

    return errors


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--manifest", type=Path, default=DEFAULT_MANIFEST, help="Path to vendor/MANIFEST")
    parser.add_argument("--vendor-dir", type=Path, default=DEFAULT_VENDOR_DIR, help="Path to vendor/ directory")
    parser.add_argument("--check", action="store_true", help="Run offline manifest and SHA-256 verification")
    sub = parser.add_subparsers(dest="command")

    p_fetch = sub.add_parser("fetch", help="Fetch pinned files from upstream")
    p_fetch.add_argument("names", nargs="*", help="Source names (default: all)")
    p_fetch.add_argument("--update-hashes", action="store_true", help="Update SHA-256 digests in MANIFEST")

    p_verify = sub.add_parser("verify-upstream", help="Re-fetch upstream and verify byte-for-byte")
    p_verify.add_argument("names", nargs="*", help="Source names (default: all)")

    args = parser.parse_args(argv)
    if args.check and args.command is not None:
        parser.error("--check cannot be combined with a subcommand")

    try:
        if args.command == "fetch":
            written = fetch_sources(
                args.manifest, args.vendor_dir, args.names, update_hashes=args.update_hashes
            )
            print(f"vendor: fetched {len(written)} file(s)")
            return 0
        if args.command == "verify-upstream":
            errors = verify_upstream(args.manifest, args.vendor_dir, args.names)
            for err in errors:
                print(f"vendor: {err}", file=sys.stderr)
            if not errors:
                print("vendor: upstream matches MANIFEST and disk")
            return 1 if errors else 0

        # Default or --check: offline verification.
        errors = check_vendor(args.manifest, args.vendor_dir)
        for err in errors:
            print(f"vendor: {err}", file=sys.stderr)
        if not errors:
            print("vendor: manifest and files verified")
        return 1 if errors else 0
    except ManifestError as exc:
        print(f"vendor: manifest error: {exc}", file=sys.stderr)
        return 2
    except VerifyError as exc:
        print(f"vendor: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
