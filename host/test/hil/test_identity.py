"""Device identity and async rename HIL tests."""
from __future__ import annotations

import pytest

from bench import Vdev, as_endpoint
import identity_smoke


@pytest.mark.hil(needs=('bare',), image='normal', targets=('vdev', 'bench'),
                 checklist=('HIL-IDENTITY',))
def test_identity(bench):
    if bench.target == 'vdev':
        assert bench.vdev_path is not None
        with Vdev(bench.vdev_path, '--device-id', '02444c010203') as proc:
            identity_smoke.run(
                bench.cli_path,
                proc.endpoint,
                probe=bench.probe_async,
                expected_id='02444c010203',
            )
        return

    assert bench.protocol_port is not None and bench.inventory is not None
    identity_smoke.run(
        bench.cli_path,
        as_endpoint(bench.protocol_port),
        probe=bench.probe_async,
        expected_id=bench.inventory.main.device_id,
    )
