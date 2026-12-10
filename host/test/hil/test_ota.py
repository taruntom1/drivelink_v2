"""OTA campaign HIL tests."""
from __future__ import annotations

import pytest

from bench import Vdev, as_endpoint
import ota_smoke


@pytest.mark.hil(needs=('bare',), image='normal', targets=('vdev',))
def test_ota_simulated(bench):
    assert bench.vdev_path is not None
    with Vdev(bench.vdev_path) as proc:
        ota_smoke.simulated(bench.cli_path, proc.endpoint)


@pytest.mark.hil(needs=('bare',), image='normal', targets=('bench',),
                 checklist=('HIL-OTA',))
def test_ota_bench(bench, evidence):
    if not bench.ota_baseline or not bench.ota_candidate:
        evidence.defer('missing --ota-baseline/--ota-candidate')
    assert bench.protocol_port is not None
    ota_smoke.run(
        bench.cli_path,
        as_endpoint(bench.protocol_port),
        bench.ota_baseline,
        bench.ota_candidate,
    )
