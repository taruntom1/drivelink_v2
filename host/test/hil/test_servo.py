"""Servo PWM HIL tests."""
from __future__ import annotations

import argparse

import pytest

from bench import as_endpoint
import servo_smoke


@pytest.mark.hil(needs=('bare',), image='normal', targets=('vdev',))
def test_servo_vdev(bench, vdev, evidence):
    args = argparse.Namespace(
        cli=bench.cli_path,
        endpoint=vdev.endpoint,
        vdev=None,
        modules='vdev',
        no_servo=False,
        confirm_first_run=False,
        pwm_pin=4,
        pwm_freq=50,
        min_us=1000,
        max_us=2000,
        loop_rate=50,
        pool_check=True,
        report=str(evidence.path('servo_vdev.json')),
        stack_wait=0.0,
    )
    servo_smoke.run(bench.cli_path, vdev.endpoint, args)


@pytest.mark.hil(
    needs=('bare',),
    image='normal',
    drives=('servo',),
    checklist=('S5-1-FUNCTION',),
    targets=('bench',),
)
def test_servo_real_no_servo(bench, evidence):
    assert bench.protocol_port is not None and bench.inventory is not None
    endpoint = as_endpoint(bench.protocol_port)
    args = argparse.Namespace(
        cli=bench.cli_path,
        endpoint=endpoint,
        vdev=None,
        modules='real',
        no_servo=True,
        confirm_first_run=False,
        pwm_pin=bench.inventory.pin_for('servo'),
        pwm_freq=50,
        min_us=1000,
        max_us=2000,
        loop_rate=1000,
        pool_check=False,
        report=str(evidence.path('servo_real_no_servo.json')),
        stack_wait=0.0,
    )
    servo_smoke.run(bench.cli_path, endpoint, args)


@pytest.mark.hil(needs=('bare',), image='normal', targets=('bench',),
                 pool=(9, tuple(servo_smoke.POOL_PINS)), checklist=('S5-1-POOL',))
def test_servo_pool(device, bench):
    args = argparse.Namespace(loop_rate=1000, modules='real')
    servo_smoke.run_pool_check(device, args, pins=bench.inventory.pool_pins(servo_smoke.POOL_PINS)[:9])
