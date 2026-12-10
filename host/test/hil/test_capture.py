"""Capture HIL tests."""
from __future__ import annotations

import pytest

import capture_smoke
from hil._helpers import endpoint_for


@pytest.mark.hil(needs=('bare',), image='normal', targets=('vdev', 'bench'),
                 checklist=('HIL-CAPTURE-MOCK',))
def test_capture_mock(request, bench):
    endpoint = endpoint_for(request, bench)
    vdev_mode = bench.target == 'vdev'
    capture_smoke.run(
        bench.cli_path,
        endpoint,
        loop_rate=200 if vdev_mode else 1000,
        expect_psram=not vdev_mode,
    )
