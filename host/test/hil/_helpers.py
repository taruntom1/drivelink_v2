"""Shared helpers for HIL pytest test modules."""
from __future__ import annotations

from pathlib import Path
import subprocess
import sys

import pytest

from bench import as_endpoint

REPO_ROOT = Path(__file__).resolve().parents[3]
UART_COMM_DIR = REPO_ROOT / 'firmware' / 'test' / 'uart_comm'


def endpoint_for(request: pytest.FixtureRequest, bench) -> str:
    if bench.target == 'vdev':
        return request.getfixturevalue('vdev').endpoint
    assert bench.protocol_port is not None
    return as_endpoint(bench.protocol_port)


def run_uart_comm_script(script_name: str, *args: str, timeout: int = 120) -> subprocess.CompletedProcess[str]:
    script = UART_COMM_DIR / script_name
    result = subprocess.run(
        [sys.executable, str(script), *args],
        cwd=str(UART_COMM_DIR),
        capture_output=True,
        encoding='utf-8',
        timeout=timeout,
    )
    print(result.stdout, end='')
    if result.stderr:
        print(result.stderr, end='', file=sys.stderr)
    assert result.returncode == 0, (script_name, result.returncode, result.stdout, result.stderr)
    return result
