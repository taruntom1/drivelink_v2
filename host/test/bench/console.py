"""Capture a hardware console without toggling its reset lines."""
from io import BytesIO
from pathlib import Path
import time


def open_console(port, baud=115200):
    import serial

    console = serial.Serial(baudrate=baud, timeout=.2)
    console.port = port
    console.dtr = False
    console.rts = False
    console.open()
    return console


def capture(port, *, seconds=None, stop=None, path=None):
    """Return the console text and stream the raw bytes to a new file if given."""
    if seconds is None and stop is None:
        raise ValueError('console capture needs a duration or a stop event')
    if path is not None:
        path = Path(path)
    with open_console(port) as console:
        with (BytesIO() if path is None else path.open('xb')) as output:
            deadline = time.monotonic() + seconds if seconds is not None else float('inf')
            while time.monotonic() < deadline and (stop is None or not stop.is_set()):
                output.write(console.read(max(1, console.in_waiting)))
                output.flush()
            if path is None:
                return output.getvalue().decode('utf-8', errors='replace')
    return path.read_text(encoding='utf-8', errors='replace')
