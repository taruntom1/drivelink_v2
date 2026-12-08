"""Test-generator HIL tests."""
from __future__ import annotations

import pytest

from hil._helpers import endpoint_for
import testgen_smoke


@pytest.mark.hil(needs=('bare',), image='normal', targets=('vdev', 'bench'),
                 checklist=('HIL-TESTGEN-MOCK',))
def test_testgen_mock(request, bench, evidence):
    endpoint = endpoint_for(request, bench)
    vdev_mode = bench.target == 'vdev'
    testgen_smoke.run(
        bench.cli_path,
        endpoint,
        loop_rate=50 if vdev_mode else 1000,
        report=str(evidence.path('testgen.json')),
        flash_write=vdev_mode,
    )
