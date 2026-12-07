"""Loop placement and console stack HIL tests."""
from __future__ import annotations

import pytest

from hil._helpers import endpoint_for
import loop_affinity_smoke


@pytest.mark.hil(needs=('bare',), image='normal', targets=('vdev', 'bench'))
def test_loop_affinity(request, bench, evidence):
    endpoint = endpoint_for(request, bench)
    console_port = bench.console_port if bench.target == 'bench' else None
    loop_affinity_smoke.run(
        bench.cli_path,
        endpoint,
        console=console_port,
        stack_seconds=35,
        bench=False,
        report=str(evidence.path('loop_affinity.json')),
    )


@pytest.mark.hil(needs=('bare', 'console'), image='bench', targets=('bench',))
def test_loop_affinity_bench(bench, evidence):
    assert bench.console_port is not None
    loop_affinity_smoke.run(
        bench.cli_path,
        endpoint_for(None, bench),
        console=bench.console_port,
        stack_seconds=35,
        bench=True,
        report=str(evidence.path('loop_affinity_bench.json')),
    )
