"""Descriptor-driven module conformance HIL tests."""
from __future__ import annotations

import pytest

from bench import Device, as_endpoint, write_json
from hil._conformance import CONFORMANCE_ELIGIBLE_GPIOS, MODULE_CATALOG, check_accounting, run_conformance_suite

# Pinless types every target registers; guards against discovery itself shrinking.
CORE_PINLESS_TYPES = frozenset({
    'actuator.mock', 'feedback.mock', 'imu.mock', 'fusion.mock', 'controller.cascade_pid',
})
from hil._helpers import endpoint_for


@pytest.mark.hil(
    needs=('bare',),
    image='normal',
    targets=('vdev', 'bench'),
    checklist=('HIL-CONFORMANCE',),
)
def test_conformance_pinless(request, bench, evidence):
    endpoint = endpoint_for(request, bench)
    cli = Device(bench.cli_path, endpoint)
    mode = 'all' if bench.target == 'vdev' else 'pinless'
    summary = run_conformance_suite(cli, target=bench.target, mode=mode, catalog=MODULE_CATALOG)
    write_json(evidence.path('conformance_pinless.json'), summary)
    evidence.metric('tested_count', len(summary['tested']))
    evidence.metric('excluded_count', len(summary['excluded']))
    check_accounting(summary)
    tested = {row['name'] for row in summary['tested']}
    assert CORE_PINLESS_TYPES <= tested, sorted(CORE_PINLESS_TYPES - tested)


@pytest.mark.hil(
    needs=('bare',),
    image='normal',
    targets=('bench',),
    pool=(1, CONFORMANCE_ELIGIBLE_GPIOS),
    checklist=('HIL-CONFORMANCE-GPIO',),
)
def test_conformance_gpio(bench, evidence):
    assert bench.protocol_port is not None and bench.inventory is not None
    pins = bench.inventory.pool_pins(CONFORMANCE_ELIGIBLE_GPIOS)
    cli = Device(bench.cli_path, as_endpoint(bench.protocol_port))
    summary = run_conformance_suite(cli, target='bench', mode='gpio', pins=pins, catalog=MODULE_CATALOG)
    write_json(evidence.path('conformance_gpio.json'), summary)
    evidence.metric('tested_count', len(summary['tested']))
    evidence.metric('skipped_insufficient_pins', summary['skipped_insufficient_pins'])
    check_accounting(summary)
    if summary['skipped_insufficient_pins']:
        # A pass must mean every local GPIO type was verified.
        evidence.defer(
            f'available unconnected pins ({len(pins)}) insufficient for: '
            + ', '.join(f"{name} (needs {need['required']})"
                        for name, need in sorted(summary['skipped_insufficient_pins'].items()))
        )
