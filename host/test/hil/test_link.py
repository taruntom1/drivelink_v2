"""Link baud-rate trial HIL tests (no pin change)."""
from __future__ import annotations

import subprocess
import time

import pytest

from bench import Device, Vdev, as_endpoint


def _run_probe(probe: str, endpoint: str, *args: str) -> dict[str, list[str]]:
    result = subprocess.run(
        [probe, endpoint, '--baud', 'auto', *args],
        capture_output=True,
        encoding='utf-8',
        timeout=60,
    )
    assert result.returncode == 0, (args, result.returncode, result.stdout, result.stderr)
    return {parts[0]: parts[1:] for line in result.stdout.splitlines() if (parts := line.split('\t'))}


def _cli_baud_trial(cli: Device) -> None:
    original = cli('get', '0:0:48')['typed_values'][0]
    trial_enum = 2 if original != 2 else 0
    try:
        cli('set', f'0:0:48={trial_enum}')
        cli('save')
        reboot = cli('reboot')
        assert reboot['link_trial_pending'] is True, reboot
        deadline = time.monotonic() + 8.0
        while True:
            try:
                if cli('info')['link_trial_ms'] > 0:
                    break
            except AssertionError:
                pass
            assert time.monotonic() < deadline, 'CLI did not observe link trial'
            time.sleep(0.2)
        confirmed = cli('link-confirm')
        assert confirmed['confirmed'] is True, confirmed
    finally:
        if cli('get', '0:0:48')['typed_values'][0] != original:
            cli('set', f'0:0:48={original}')
            cli('save')
            cli('reboot')
            deadline = time.monotonic() + 8.0
            while True:
                try:
                    if cli('link-confirm')['confirmed'] is True:
                        break
                except AssertionError:
                    pass
                assert time.monotonic() < deadline, 'CLI could not restore original baud'
                time.sleep(0.2)


def _probe_baud_trial(probe: str, endpoint: str) -> None:
    initial = _run_probe(probe, endpoint, 'state')
    baud_str, tx_pin, rx_pin = initial['RUNNING'][0].split()
    trial_baud = '460800' if baud_str != '460800' else '115200'
    try:
        out = _run_probe(probe, endpoint, 'trial', trial_baud, tx_pin, rx_pin)
        assert out['OUTCOME'] == ['Confirmed'], out
        assert out['RUNNING'][0] == f'{trial_baud} {tx_pin} {rx_pin}', out
    finally:
        current = _run_probe(probe, endpoint, 'state')
        if current['RUNNING'][0] != f'{baud_str} {tx_pin} {rx_pin}':
            restored = _run_probe(probe, endpoint, 'trial', baud_str, tx_pin, rx_pin)
            assert restored['OUTCOME'] == ['Confirmed'], restored


@pytest.mark.hil(needs=('bare',), image='normal', targets=('vdev', 'bench'),
                 checklist=('HIL-LINK-RATE',))
def test_link_rate_trial(bench):
    if bench.target == 'vdev':
        assert bench.vdev_path is not None
        with Vdev(bench.vdev_path, '--link-trial-ms', '5000') as proc:
            if bench.probe_link:
                _probe_baud_trial(bench.probe_link, proc.endpoint)
            else:
                _cli_baud_trial(Device(bench.cli_path, proc.endpoint))
        return

    assert bench.protocol_port is not None
    endpoint = as_endpoint(bench.protocol_port)
    if bench.probe_link:
        _probe_baud_trial(bench.probe_link, endpoint)
    else:
        _cli_baud_trial(Device(bench.cli_path, endpoint))
