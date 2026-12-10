"""Clock synchronization HIL tests."""
from __future__ import annotations

import argparse

import pytest

from hil._helpers import endpoint_for
import time_smoke


@pytest.mark.hil(needs=('bare',), image='normal', targets=('vdev', 'bench'),
                 checklist=('HIL-CLOCK',))
def test_time_sync(request, bench, evidence):
    endpoint = endpoint_for(request, bench)
    vdev_mode = bench.target == 'vdev'
    args = argparse.Namespace(
        cli=bench.cli_path,
        endpoint=endpoint,
        duration=1 if vdev_mode else 180,
        report=str(evidence.path('time_smoke.json')),
        traffic=vdev_mode,
        warmup_only=vdev_mode,
        jitter_us=2000.0,
        change_us=2000.0,
    )
    summary = time_smoke.run(args)
    if isinstance(summary, dict) and 'rtt_p95_us' in summary:
        evidence.metric('rtt_p95_us', summary['rtt_p95_us'])
