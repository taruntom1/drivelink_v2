"""Core, protocol, safety, and source HIL tests."""
from __future__ import annotations

import pytest

import hardware_smoke
from hil._helpers import endpoint_for, run_uart_comm_script


@pytest.mark.hil(needs=('bare',), image='normal', targets=('vdev', 'bench'))
def test_hardware_smoke(request, bench, evidence):
    endpoint = endpoint_for(request, bench)
    hardware_smoke.run(bench.cli_path, endpoint, report=str(evidence.path('hardware_smoke.json')))


@pytest.mark.hil(needs=('bare',), image='normal', targets=('bench',))
def test_smoke_protocol_firmware(bench):
    assert bench.protocol_port is not None
    run_uart_comm_script('smoke_protocol_firmware.py', '--port', bench.protocol_port)


@pytest.mark.hil(needs=('bare',), image='normal', targets=('bench',))
def test_smoke_core_firmware(bench):
    assert bench.protocol_port is not None
    run_uart_comm_script('smoke_core_firmware.py', '--port', bench.protocol_port)


@pytest.mark.hil(needs=('bare',), image='bench', targets=('bench',))
def test_smoke_core_safe_mode(bench):
    assert bench.protocol_port is not None
    run_uart_comm_script('smoke_core_firmware.py', '--port', bench.protocol_port, '--safe-mode')


@pytest.mark.hil(needs=('bare',), image='normal', targets=('bench',))
def test_smoke_safety_firmware(bench):
    assert bench.protocol_port is not None
    run_uart_comm_script('smoke_safety_firmware.py', '--port', bench.protocol_port)


@pytest.mark.hil(needs=('bare',), image='bench', targets=('bench',))
def test_smoke_safety_bench(bench):
    assert bench.protocol_port is not None
    run_uart_comm_script('smoke_safety_firmware.py', '--port', bench.protocol_port, '--bench')


@pytest.mark.hil(needs=('bare',), image='bench', targets=('bench',))
def test_smoke_safety_wdt(bench):
    assert bench.protocol_port is not None
    run_uart_comm_script('smoke_safety_firmware.py', '--port', bench.protocol_port, '--bench', '--wdt')


@pytest.mark.hil(needs=('bare',), image='normal', targets=('bench',))
def test_smoke_sources_firmware(bench, evidence):
    assert bench.protocol_port is not None
    run_uart_comm_script(
        'smoke_sources_firmware.py',
        '--port',
        bench.protocol_port,
        '--report',
        str(evidence.path('smoke_sources.json')),
    )
