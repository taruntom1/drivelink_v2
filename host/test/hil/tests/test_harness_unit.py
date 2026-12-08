"""Offline unit tests for the pytest HIL harness (host/test/hil/conftest.py)."""
from __future__ import annotations

import json
import os
from pathlib import Path
import subprocess
import sys

HIL_DIR = Path(__file__).resolve().parents[1]
HOST_TEST_DIR = HIL_DIR.parent
REPO_ROOT = HIL_DIR.parents[2]
EXAMPLE_TOML = REPO_ROOT / 'docs' / 'bench.example.toml'

if str(HOST_TEST_DIR) not in sys.path:
    sys.path.insert(0, str(HOST_TEST_DIR))

from bench import BenchLock  # noqa: E402


def _write_temp_suite(tmp_path: Path, test_code: str, inventory_text: str | None = None) -> tuple[Path, Path]:
    suite = tmp_path / 'suite'
    suite.mkdir()
    (suite / 'conftest.py').write_text('from hil.conftest import *\n', encoding='utf-8')
    (suite / 'test_sample.py').write_text(test_code, encoding='utf-8')
    inv_path = tmp_path / 'bench.local.toml'
    if inventory_text is None:
        raw = EXAMPLE_TOML.read_text(encoding='utf-8')
        raw = raw.replace('usb_serial = "5A7B000001"', 'port = "COM99"')
        inv_path.write_text(raw, encoding='utf-8')
    else:
        inv_path.write_text(inventory_text, encoding='utf-8')
    return suite, inv_path


def _run_pytest(suite: Path, *args: str) -> subprocess.CompletedProcess[str]:
    env = dict(os.environ)
    existing = env.get('PYTHONPATH', '')
    env['PYTHONPATH'] = f'{HOST_TEST_DIR}{os.pathsep}{existing}' if existing else str(HOST_TEST_DIR)
    return subprocess.run(
        [sys.executable, '-m', 'pytest', '-c', str(HIL_DIR / 'pytest.ini'),
         '--rootdir', str(suite), '--confcutdir', str(suite), 'test_sample.py', *args],
        cwd=suite,
        env=env,
        capture_output=True,
        text=True,
        timeout=30,
    )


def test_missing_hil_marker_fails_collection(tmp_path: Path) -> None:
    suite, _ = _write_temp_suite(tmp_path, 'def test_unmarked():\n    pass\n')
    result = _run_pytest(suite, '--collect-only')
    assert result.returncode != 0
    assert 'missing @pytest.mark.hil' in (result.stdout + result.stderr), (result.stdout, result.stderr)


def test_unknown_hil_marker_argument_fails_collection(tmp_path: Path) -> None:
    suite, _ = _write_temp_suite(
        tmp_path,
        'import pytest\n@pytest.mark.hil(bogus=True)\ndef test_bad():\n    pass\n',
    )
    result = _run_pytest(suite, '--collect-only')
    assert result.returncode != 0
    assert 'unknown @pytest.mark.hil argument' in (result.stdout + result.stderr)


def test_bench_defers_missing_tag_image_mismatch_and_unapproved_pins(tmp_path: Path) -> None:
    code = """
import pytest

@pytest.mark.hil(needs=('bare', 'fixture'), image='normal', targets=('bench',))
def test_needs_fixture():
    pass

@pytest.mark.hil(needs=('bare',), image='hil-app', targets=('bench',))
def test_needs_hil_app():
    pass

@pytest.mark.hil(needs=('bare',), image='normal', drives=('pwm', 'enc_a'), targets=('bench',))
def test_needs_pins():
    pass
"""
    suite, inv_path = _write_temp_suite(tmp_path, code)
    evidence = tmp_path / 'evidence'
    result = _run_pytest(
        suite,
        '--target',
        'bench',
        '--inventory',
        str(inv_path),
        '--image',
        'normal',
        '--evidence',
        str(evidence),
        '-rs',
    )
    assert result.returncode in (0, 5), (result.stdout, result.stderr)
    assert 'HIL deferred tests' in result.stdout
    assert 'missing-tag: fixture' in result.stdout
    assert 'image: requires hil-app, active normal' in result.stdout
    assert 'missing-harness-role: enc_a' in result.stdout
    assert 'pin-approval-required' in result.stdout

    deferred_data = json.loads((evidence / 'deferred.json').read_text(encoding='utf-8'))
    assert len(deferred_data['deferred']) == 3
    by_name = {entry['nodeid'].split('::')[-1]: entry['reasons'] for entry in deferred_data['deferred']}
    assert by_name['test_needs_fixture'] == ['missing-tag: fixture']
    assert by_name['test_needs_hil_app'] == ['image: requires hil-app, active normal']
    assert 'missing-harness-role: enc_a' in by_name['test_needs_pins']
    assert 'pin-approval-required: pass --confirm-pins after verifying bare board' in by_name['test_needs_pins']


def test_allow_powered_refused_without_tty(tmp_path: Path) -> None:
    suite, inv_path = _write_temp_suite(
        tmp_path,
        'import pytest\n@pytest.mark.hil()\ndef test_ok():\n    pass\n',
    )
    result = _run_pytest(
        suite,
        '--target',
        'bench',
        '--inventory',
        str(inv_path),
        '--allow-powered',
    )
    assert result.returncode != 0
    assert '--allow-powered requires an interactive terminal' in (result.stdout + result.stderr)


def test_powered_inventory_refused_without_allow_powered(tmp_path: Path) -> None:
    powered = EXAMPLE_TOML.read_text(encoding='utf-8').replace('driver_supply = false', 'driver_supply = true')
    suite, inv_path = _write_temp_suite(
        tmp_path,
        'import pytest\n@pytest.mark.hil()\ndef test_ok():\n    pass\n',
        inventory_text=powered,
    )
    result = _run_pytest(suite, '--target', 'bench', '--inventory', str(inv_path))
    assert result.returncode != 0
    assert 'driver_supply=true or motor=true' in (result.stdout + result.stderr)


def test_active_bench_lock_aborts_before_touching_board(tmp_path: Path) -> None:
    suite, inv_path = _write_temp_suite(
        tmp_path,
        """
import pytest

@pytest.mark.hil(needs=('bare',), image='normal', targets=('bench',))
def test_uses_bench(bench):
    raise AssertionError('should not run when lock is held')
""",
    )
    lock_path = tmp_path / 'bench.lock'
    with BenchLock(lock_path, command='other-holder'):
        result = _run_pytest(
            suite,
            '--target',
            'bench',
            '--inventory',
            str(inv_path),
            '--cli',
            'fake-cli',
            '--lock-path',
            str(lock_path),
        )
    assert result.returncode != 0
    assert 'other-holder' in (result.stdout + result.stderr), (result.stdout, result.stderr)
    assert 'should not run when lock is held' not in (result.stdout + result.stderr)


def test_uart_comm_collects_all_22_tests_under_hil_app(tmp_path: Path) -> None:
    inv_path = tmp_path / 'bench.local.toml'
    inv_path.write_text(
        EXAMPLE_TOML.read_text(encoding='utf-8').replace('usb_serial = "5A7B000001"', 'port = "COM99"'),
        encoding='utf-8',
    )
    evidence = tmp_path / 'evidence'
    result = subprocess.run(
        [
            sys.executable,
            '-m',
            'pytest',
            '-c',
            str(HIL_DIR / 'pytest.ini'),
            str(HIL_DIR / 'test_uart_comm.py'),
            '--target',
            'bench',
            '--inventory',
            str(inv_path),
            '--image',
            'normal',
            '--evidence',
            str(evidence),
            '-rs',
        ],
        capture_output=True,
        text=True,
        timeout=30,
    )
    assert result.returncode in (0, 5), (result.stdout, result.stderr)
    deferred_data = json.loads((evidence / 'deferred.json').read_text(encoding='utf-8'))
    assert len(deferred_data['deferred']) == 22
    assert all(entry['image'] == 'hil-app' for entry in deferred_data['deferred'])

