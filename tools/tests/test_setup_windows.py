"""Tests for tools/setup_windows.py (offline, stdlib only)."""
import hashlib
import io
from pathlib import Path
import sys
import tempfile
import unittest
from unittest import mock
import zipfile

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import setup_windows  # noqa: E402
from validation import config  # noqa: E402


def make_zip_bytes(entries, symlinks=()):
    buf = io.BytesIO()
    with zipfile.ZipFile(buf, 'w', compression=zipfile.ZIP_DEFLATED) as archive:
        for name, data in entries.items():
            archive.writestr(name, data)
        for name, target in symlinks:
            info = zipfile.ZipInfo(name)
            info.create_system = 3
            info.external_attr = (0o120777 << 16)
            archive.writestr(info, target)
    return buf.getvalue()


class FakeResponse(io.BytesIO):
    def __enter__(self):
        return self

    def __exit__(self, exc_type, exc, tb):
        self.close()
        return False


class SetupWindowsTest(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.root = Path(folder.name)
        self.dest = self.root / 'tools' / f'ccache-{config.CCACHE_WIN_VERSION}'

    def test_check_fails_when_missing_and_passes_when_present(self):
        with mock.patch.object(sys, 'stderr', io.StringIO()):
            self.assertEqual(setup_windows.main(['ccache', '--check', '--dir', str(self.dest)]), 1)
        self.dest.mkdir(parents=True)
        (self.dest / 'ccache.exe').write_bytes(b'MZ')
        with mock.patch.object(sys, 'stdout', io.StringIO()) as out:
            self.assertEqual(setup_windows.main(['ccache', '--check', '--dir', str(self.dest)]), 0)
        self.assertIn('ok at', out.getvalue())

    def test_install_verifies_sha256_strips_top_dir_and_is_idempotent(self):
        payload = make_zip_bytes({
            f'ccache-{config.CCACHE_WIN_VERSION}-windows-x86_64/ccache.exe': b'fake-ccache-exe',
            f'ccache-{config.CCACHE_WIN_VERSION}-windows-x86_64/README.txt': b'docs',
        })
        digest = hashlib.sha256(payload).hexdigest()
        urlopen = mock.Mock(side_effect=lambda url, timeout=120: FakeResponse(payload))

        with mock.patch.object(sys, 'stdout', io.StringIO()):
            exe = setup_windows.install_ccache(
                self.dest, expected_sha256=digest, urlopen=urlopen,
            )
        self.assertEqual(exe, self.dest / 'ccache.exe')
        self.assertEqual(exe.read_bytes(), b'fake-ccache-exe')
        self.assertEqual((self.dest / 'README.txt').read_bytes(), b'docs')
        self.assertEqual(urlopen.call_count, 1)
        self.assertEqual(list(self.dest.parent.glob('ccache-*.zip')), [])
        self.assertEqual(list(self.dest.parent.glob('ccache-stage-*')), [])

        # Second call skips download when already installed.
        with mock.patch.object(sys, 'stdout', io.StringIO()):
            again = setup_windows.install_ccache(
                self.dest, expected_sha256=digest, urlopen=urlopen,
            )
        self.assertEqual(again, exe)
        self.assertEqual(urlopen.call_count, 1)

        # --force re-downloads and replaces existing contents.
        new_payload = make_zip_bytes({'ccache.exe': b'reinstalled'})
        new_digest = hashlib.sha256(new_payload).hexdigest()
        urlopen_force = mock.Mock(return_value=FakeResponse(new_payload))
        with mock.patch.object(sys, 'stdout', io.StringIO()):
            setup_windows.install_ccache(
                self.dest, force=True, expected_sha256=new_digest, urlopen=urlopen_force,
            )
        self.assertEqual(exe.read_bytes(), b'reinstalled')
        self.assertFalse((self.dest / 'README.txt').exists())

    def test_sha256_mismatch_fails_and_cleans_temp_files(self):
        payload = make_zip_bytes({'ccache.exe': b'tampered'})
        urlopen = mock.Mock(return_value=FakeResponse(payload))
        with self.assertRaisesRegex(setup_windows.SetupError, 'SHA-256 mismatch'):
            setup_windows.install_ccache(
                self.dest, expected_sha256='0' * 64, urlopen=urlopen,
            )
        self.assertFalse(self.dest.exists())
        self.assertEqual(list(self.dest.parent.glob('ccache-*.zip')), [])

    def test_zip_slip_and_symlinks_are_rejected(self):
        for label, payload in (
            ('parent traversal', make_zip_bytes({'pkg/../evil.exe': b'x'})),
            ('absolute path', make_zip_bytes({'/evil.exe': b'x'})),
            ('drive letter', make_zip_bytes({'C:/evil.exe': b'x'})),
            ('symlink', make_zip_bytes({'pkg/ccache.exe': b'x'}, symlinks=[('pkg/link', b'/etc/passwd')])),
        ):
            with self.subTest(label=label):
                digest = hashlib.sha256(payload).hexdigest()
                urlopen = mock.Mock(return_value=FakeResponse(payload))
                with self.assertRaises(setup_windows.SetupError):
                    setup_windows.install_ccache(
                        self.dest, expected_sha256=digest, urlopen=urlopen,
                    )
                self.assertFalse(self.dest.exists())
                self.assertFalse((self.root / 'evil.exe').exists())
                self.assertEqual(list(self.dest.parent.glob('ccache-stage-*')), [])

    def test_archive_without_ccache_exe_is_rejected(self):
        payload = make_zip_bytes({'pkg/other.txt': b'nope'})
        digest = hashlib.sha256(payload).hexdigest()
        urlopen = mock.Mock(return_value=FakeResponse(payload))
        with self.assertRaisesRegex(setup_windows.SetupError, 'did not contain ccache.exe'):
            setup_windows.install_ccache(
                self.dest, expected_sha256=digest, urlopen=urlopen,
            )
        self.assertFalse(self.dest.exists())

    def test_arm_install_and_check_verify_sha256_and_gcc_version(self):
        arm_dest = self.root / 'tools' / f'arm-gnu-toolchain-{config.ARM_TOOLCHAIN_VERSION}'
        with mock.patch.object(sys, 'stderr', io.StringIO()):
            self.assertEqual(setup_windows.main(['arm', '--check', '--dir', str(arm_dest)]), 1)

        prefix = f'arm-gnu-toolchain-{config.ARM_TOOLCHAIN_VERSION}-mingw-w64-x86_64-arm-none-eabi'
        payload = make_zip_bytes({f'{prefix}/bin/arm-none-eabi-gcc.exe': b'MZ'})
        digest = hashlib.sha256(payload).hexdigest()
        urlopen = mock.Mock(return_value=FakeResponse(payload))
        verify = mock.Mock()
        with mock.patch.object(sys, 'stdout', io.StringIO()):
            exe = setup_windows.install_arm(
                arm_dest, expected_sha256=digest, urlopen=urlopen, verify_exe=verify,
            )
        self.assertEqual(exe, arm_dest / 'bin' / 'arm-none-eabi-gcc.exe')
        verify.assert_called_once()

        good_proc = mock.Mock(stdout=config.ARM_GCC_VERSION + '\n')
        with mock.patch.object(setup_windows.subprocess, 'run', return_value=good_proc), \
                mock.patch.object(sys, 'stdout', io.StringIO()) as out:
            self.assertEqual(setup_windows.main(['arm', '--check', '--dir', str(arm_dest)]), 0)
        self.assertIn('ok at', out.getvalue())

        bad_proc = mock.Mock(stdout='13.2.1\n')
        with mock.patch.object(setup_windows.subprocess, 'run', return_value=bad_proc), \
                mock.patch.object(sys, 'stderr', io.StringIO()) as err:
            self.assertEqual(setup_windows.main(['arm', '--check', '--dir', str(arm_dest)]), 1)
        self.assertIn(config.ARM_GCC_VERSION, err.getvalue())


if __name__ == '__main__':
    unittest.main()
