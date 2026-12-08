"""IMU HIL tests."""
from __future__ import annotations

import pytest

from bench import as_endpoint
from hil._helpers import endpoint_for
import imu_smoke


@pytest.mark.hil(needs=('bare',), image='normal', targets=('vdev', 'bench'),
                 checklist=('HIL-IMU-MOCK',))
def test_imu_mock(request, bench):
    endpoint = endpoint_for(request, bench)
    imu_smoke.run(bench.cli_path, endpoint, modules='mock')


@pytest.mark.hil(
    needs=('bare',),
    image='normal',
    drives=('imu_sda', 'imu_scl'),
    checklist=('HIL-IMU-MISSING',),
    targets=('bench',),
)
def test_imu_missing_sensor(bench):
    assert bench.protocol_port is not None and bench.inventory is not None
    imu_smoke.run(
        bench.cli_path,
        as_endpoint(bench.protocol_port),
        modules='real',
        missing_sensor=True,
        sda=bench.inventory.pin_for('imu_sda'),
        scl=bench.inventory.pin_for('imu_scl'),
    )
