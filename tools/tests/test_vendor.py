"""Tests for tools/vendor.py."""

from __future__ import annotations

import hashlib
import sys
import tempfile
import unittest
from pathlib import Path

import yaml

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import vendor  # noqa: E402


def _make_manifest(
    root: Path,
    *,
    files_data: dict[str, bytes] | None = None,
    commit: str = "a" * 40,
    license_file: str = "LICENSE",
    name: str = "demo_lib",
    extra_manifest_files: list[dict] | None = None,
) -> tuple[Path, Path]:
    vendor_dir = root / "vendor"
    vendor_dir.mkdir(exist_ok=True)
    src_dir = vendor_dir / name
    src_dir.mkdir(exist_ok=True)
    payloads = files_data or {
        "LICENSE": b"BSD-3-Clause\n",
        "include/demo.h": b"#pragma once\n",
    }
    entries = []
    for rel, content in payloads.items():
        fpath = src_dir / rel
        fpath.parent.mkdir(parents=True, exist_ok=True)
        fpath.write_bytes(content)
        entries.append(
            {
                "src": rel,
                "dst": rel,
                "sha256": hashlib.sha256(content).hexdigest(),
            }
        )
    if extra_manifest_files:
        entries.extend(extra_manifest_files)
    doc = {
        "schema_version": 1,
        "sources": [
            {
                "name": name,
                "upstream": "https://github.com/example/demo",
                "ref": "v1.0.0",
                "commit": commit,
                "license": "BSD-3-Clause",
                "license_file": license_file,
                "raw_url_template": "https://raw.githubusercontent.com/example/demo/{commit}/{src}",
                "files": entries,
            }
        ],
    }
    manifest_path = vendor_dir / "MANIFEST"
    manifest_path.write_text(yaml.safe_dump(doc, sort_keys=False), encoding="utf-8")
    return manifest_path, vendor_dir


class VendorCheckTest(unittest.TestCase):
    def test_valid_manifest_passes(self):
        with tempfile.TemporaryDirectory() as tmp:
            manifest, vdir = _make_manifest(Path(tmp))
            self.assertEqual(vendor.check_vendor(manifest, vdir), [])
            self.assertEqual(vendor.main(["--manifest", str(manifest), "--vendor-dir", str(vdir), "--check"]), 0)

    def test_corrupted_byte_fails(self):
        with tempfile.TemporaryDirectory() as tmp:
            manifest, vdir = _make_manifest(Path(tmp))
            (vdir / "demo_lib" / "include" / "demo.h").write_bytes(b"#pragma once\r\n")
            errors = vendor.check_vendor(manifest, vdir)
            self.assertEqual(len(errors), 1)
            self.assertIn("SHA-256 mismatch", errors[0])

    def test_missing_file_fails(self):
        with tempfile.TemporaryDirectory() as tmp:
            manifest, vdir = _make_manifest(Path(tmp))
            (vdir / "demo_lib" / "include" / "demo.h").unlink()
            errors = vendor.check_vendor(manifest, vdir)
            self.assertEqual(len(errors), 1)
            self.assertIn("missing vendored file", errors[0])

    def test_extra_unlisted_file_fails(self):
        with tempfile.TemporaryDirectory() as tmp:
            manifest, vdir = _make_manifest(Path(tmp))
            (vdir / "demo_lib" / "extra.txt").write_bytes(b"oops")
            errors = vendor.check_vendor(manifest, vdir)
            self.assertEqual(len(errors), 1)
            self.assertIn("unlisted file", errors[0])

    def test_unlisted_directory_in_vendor_fails(self):
        with tempfile.TemporaryDirectory() as tmp:
            manifest, vdir = _make_manifest(Path(tmp))
            (vdir / "rogue_dir").mkdir()
            errors = vendor.check_vendor(manifest, vdir)
            self.assertEqual(len(errors), 1)
            self.assertIn("unlisted directory", errors[0])

    def test_schema_rejects_bad_commit_path_traversal_and_aux(self):
        with tempfile.TemporaryDirectory() as tmp:
            manifest, _ = _make_manifest(Path(tmp), commit="abc")
            with self.assertRaises(vendor.ManifestError):
                vendor.load_manifest(manifest)

        with tempfile.TemporaryDirectory() as tmp:
            manifest, _ = _make_manifest(
                Path(tmp),
                extra_manifest_files=[{"src": "../secret", "dst": "secret", "sha256": "0" * 64}],
            )
            with self.assertRaises(vendor.ManifestError):
                vendor.load_manifest(manifest)

        with tempfile.TemporaryDirectory() as tmp:
            manifest, _ = _make_manifest(Path(tmp), name="aux")
            with self.assertRaises(vendor.ManifestError):
                vendor.load_manifest(manifest)


class VendorFetchAndVerifyTest(unittest.TestCase):
    def test_fetch_and_verify_upstream_roundtrip(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            remote = {
                "https://raw.githubusercontent.com/example/demo/"
                + ("b" * 40)
                + "/LICENSE": b"BSD-3-Clause\n",
                "https://raw.githubusercontent.com/example/demo/"
                + ("b" * 40)
                + "/mcu/STM32F411C%28C-E%29Ux.xml": b"<Mcu/>\n",
            }
            vdir = root / "vendor"
            vdir.mkdir()
            manifest = vdir / "MANIFEST"
            doc = {
                "schema_version": 1,
                "sources": [
                    {
                        "name": "demo_lib",
                        "upstream": "https://github.com/example/demo",
                        "ref": "v1.0.0",
                        "commit": "b" * 40,
                        "license": "BSD-3-Clause",
                        "license_file": "LICENSE",
                        "raw_url_template": "https://raw.githubusercontent.com/example/demo/{commit}/{src}",
                        "files": [
                            {"src": "LICENSE", "dst": "LICENSE", "sha256": "0" * 64},
                            {
                                "src": "mcu/STM32F411C(C-E)Ux.xml",
                                "dst": "mcu/STM32F411C(C-E)Ux.xml",
                                "sha256": "0" * 64,
                            },
                        ],
                    }
                ],
            }
            manifest.write_text(yaml.safe_dump(doc, sort_keys=False), encoding="utf-8")

            def fake_download(url: str) -> bytes:
                return remote[url]

            written = vendor.fetch_sources(
                manifest, vdir, ["demo_lib"], update_hashes=True, downloader=fake_download
            )
            self.assertEqual(len(written), 2)
            self.assertEqual(vendor.check_vendor(manifest, vdir), [])
            self.assertEqual(
                vendor.verify_upstream(manifest, vdir, ["demo_lib"], downloader=fake_download), []
            )

            # Mutating upstream triggers verify_upstream failure.
            def mutated_download(url: str) -> bytes:
                return b"tampered" if url.endswith("LICENSE") else remote[url]

            errs = vendor.verify_upstream(manifest, vdir, ["demo_lib"], downloader=mutated_download)
            self.assertEqual(len(errs), 1)
            self.assertIn("upstream mismatch", errs[0])

            # Fetch without --update-hashes refuses mismatched content.
            with self.assertRaises(vendor.VerifyError):
                vendor.fetch_sources(
                    manifest, vdir, ["demo_lib"], update_hashes=False, downloader=mutated_download
                )


if __name__ == "__main__":
    unittest.main()
