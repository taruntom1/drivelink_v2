"""Collect firmware/test/uart_comm/pytest_uart_comm.py under the hil-app image."""
from __future__ import annotations

import sys
import time
from typing import Generator

import pytest

from hil._helpers import UART_COMM_DIR

if str(UART_COMM_DIR) not in sys.path:
    sys.path.insert(0, str(UART_COMM_DIR))

from protocol import UartCommProto  # noqa: E402
import pytest_uart_comm as _uart_comm  # noqa: E402


@pytest.fixture(scope='module')
def proto(bench) -> Generator[UartCommProto, None, None]:
    import serial

    assert bench.protocol_port is not None
    ser = serial.Serial(bench.protocol_port, 921600, timeout=3.0)
    time.sleep(0.1)
    p = UartCommProto(ser)
    p.reset_input()

    try:
        # First open after flash/reset on CH343 can drop the first frame while booting.
        for attempt in range(7):
            p.send_command(0x01, b'\x55')
            try:
                msg_type, payload = p.read_frame(timeout=0.7)
                if msg_type == 0x41 and payload == b'\x55':
                    break
            except TimeoutError:
                if attempt == 6:
                    raise
        else:
            raise AssertionError('Pre-test ping failed')
    except Exception as exc:
        ser.close()
        pytest.fail(f'Cannot communicate with uart_comm hil-app firmware: {exc}')

    try:
        yield p
    finally:
        ser.close()


@pytest.fixture(autouse=True)
def flush_between_tests(proto: UartCommProto) -> Generator[None, None, None]:
    proto.reset_input()
    yield
    time.sleep(0.02)
    proto.reset_input()


def _wrap_uart_comm_test(target_fn):
    @pytest.mark.hil(needs=('bare',), image='hil-app', targets=('bench',))
    def _wrapped(proto: UartCommProto) -> None:
        target_fn(proto)

    _wrapped.__name__ = target_fn.__name__
    _wrapped.__qualname__ = target_fn.__name__
    _wrapped.__doc__ = target_fn.__doc__
    _wrapped.__module__ = __name__
    return _wrapped


for _name, _fn in list(vars(_uart_comm).items()):
    if _name.startswith('test_') and callable(_fn):
        globals()[_name] = _wrap_uart_comm_test(_fn)
