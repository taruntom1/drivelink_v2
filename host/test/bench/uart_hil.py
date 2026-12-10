"""Open the standalone UART HIL app and verify its readiness ping."""
import sys
import time
from pathlib import Path


def open_ready(port):
    import serial

    directory = Path(__file__).resolve().parents[3] / 'firmware' / 'test' / 'uart_comm'
    if str(directory) not in sys.path:
        sys.path.insert(0, str(directory))
    from protocol import UartCommProto

    serial_port = serial.Serial(port, 921600, timeout=3.0)
    try:
        time.sleep(.1)
        proto = UartCommProto(serial_port)
        proto.reset_input()
        for _ in range(7):
            proto.send_command(0x01, b'\x55')
            try:
                if proto.read_frame(timeout=.7) == (0x41, b'\x55'):
                    return serial_port, proto
            except TimeoutError:
                continue
        raise RuntimeError('UART HIL app did not echo the readiness ping')
    except BaseException:
        serial_port.close()
        raise
