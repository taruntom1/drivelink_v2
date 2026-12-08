"""Motor controller HIL tests (mock, stall, and bare-board pins)."""
from __future__ import annotations

import argparse

import pytest

from bench import Vdev, as_endpoint
from hil._helpers import endpoint_for
import motor_smoke


@pytest.mark.hil(needs=('bare',), image='normal', targets=('vdev', 'bench'),
                 checklist=('HIL-MOTOR-MOCK',))
def test_motor_mock(request, bench, evidence):
    endpoint = endpoint_for(request, bench)
    motor_smoke.run(
        bench.cli_path,
        endpoint,
        loop_rate=50,
        report=str(evidence.path('motor_mock.json')),
    )


@pytest.mark.hil(needs=('bare',), image='bench', targets=('vdev', 'bench'),
                 checklist=('HIL-MOTOR-STALL',))
def test_motor_mock_stall(bench, evidence):
    if bench.target == 'vdev':
        assert bench.vdev_path is not None
        with Vdev(bench.vdev_path, '--allow-crash') as proc:
            motor_smoke.run(
                bench.cli_path,
                proc.endpoint,
                loop_rate=50,
                report=str(evidence.path('motor_stall.json')),
                stall_ms=2000,
            )
        return

    assert bench.protocol_port is not None
    motor_smoke.run(
        bench.cli_path,
        as_endpoint(bench.protocol_port),
        loop_rate=50,
        report=str(evidence.path('motor_stall.json')),
        stall_ms=2000,
    )


@pytest.mark.hil(
    needs=('bare',),
    image='normal',
    drives=('pwm', 'dir', 'enc_a', 'enc_b'),
    checklist=('HIL-MOTOR-FUNCTION',),
    targets=('bench',),
)
def test_motor_real_no_motor(bench, evidence):
    assert bench.protocol_port is not None and bench.inventory is not None
    args = argparse.Namespace(
        cli=bench.cli_path,
        endpoint=as_endpoint(bench.protocol_port),
        modules='real',
        no_motor=True,
        pool_check=False,
        freq_check=False,
        pwm_freq=None,
        glitch_ns=None,
        confirm_first_run=False,
        pwm_pin=bench.inventory.pin_for('pwm'),
        dir_pin=bench.inventory.pin_for('dir'),
        enc_a=bench.inventory.pin_for('enc_a'),
        enc_b=bench.inventory.pin_for('enc_b'),
        cpr=1440.0,
        gear=1.0,
        invert_motor=False,
        invert_encoder=False,
        no_pullup=False,
        duty_cap=0.2,
        probe_duty=0.1,
        velocity_limit=4.0,
        vel_kp=0.02,
        vel_ki=0.1,
        pos_kp=2.0,
        pos_ki=0.0,
        velocity_target=2.0,
        velocity_tolerance=0.5,
        position_step=1.0,
        position_tolerance=0.15,
        loop_rate=1000,
        stall=False,
        stall_ms=2000,
        stack_wait=0.0,
        report=str(evidence.path('motor_real_no_motor.json')),
    )
    motor_smoke.run_real(bench.cli_path, args.endpoint, args)


@pytest.mark.hil(needs=('bare',), image='normal', targets=('bench',),
                 pool=(14, tuple(motor_smoke.POOL_PINS)), checklist=('HIL-MOTOR-POOL',))
def test_motor_pool(device, bench):
    args = argparse.Namespace(stack_wait=0.0)
    motor_smoke.pool_check(device, args, pins=bench.inventory.pool_pins(motor_smoke.POOL_PINS)[:14])
