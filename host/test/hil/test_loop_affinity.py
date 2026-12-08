"""Loop placement and console stack HIL tests."""
from __future__ import annotations

import os

import pytest

from bench import read_json, stacks
from hil._helpers import endpoint_for
import loop_affinity_smoke


@pytest.mark.hil(needs=('bare',), image='normal', targets=('vdev', 'bench'),
                 checklist=('HIL-AFFINITY',))
def test_loop_affinity(request, bench, evidence):
    loop_affinity_smoke.run(bench.cli_path, endpoint_for(request, bench),
                           report=str(evidence.path('loop_affinity.json')))


def observe(bench, evidence):
    if bench.console_port is None:
        evidence.defer('main console unavailable')
    report = evidence.path('loop_affinity.json')
    loop_affinity_smoke.run(bench.cli_path, endpoint_for(None, bench), console=bench.console_port,
                           stack_seconds=35, bench=bench.image == 'bench', report=str(report),
                           console_log=evidence.path('console.log'))
    free = read_json(report)['stacks']
    evidence.metric('stacks', free)
    path = os.environ.get('DRIVELINK_HIL_STACK_BASELINE')
    baseline = read_json(path)[bench.image] if path else {}
    evidence.metric('stack_baseline_seeded', bool(baseline))
    stacks.require_baseline(free, baseline)


@pytest.mark.hil(needs=('bare', 'console'), image='normal', targets=('bench',),
                 checklist=('HIL-STACK-NORMAL',))
def test_loop_affinity_console(bench, evidence):
    observe(bench, evidence)


@pytest.mark.hil(needs=('bare', 'console'), image='bench', targets=('bench',),
                 checklist=('HIL-STACK-BENCH',))
def test_loop_affinity_bench(bench, evidence):
    observe(bench, evidence)
