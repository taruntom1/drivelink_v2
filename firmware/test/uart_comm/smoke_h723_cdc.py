"""Check the time protocol on an unloaded M7a STM32H723 USB CDC bench."""

import argparse
import json
import statistics
import struct
import time

import serial
from serial.tools import list_ports

from protocol import UartCommProto, time_ping_payload
from smoke_protocol_firmware import TIME_REQUEST, TIME_RESPONSE, TIME_VERSION, wait_for

VID_PID = (0x1209, 0x0010)  # Shared private test identity. Never select by VID/PID alone.
PRODUCT = 'DriveLink WeAct MiniSTM32H723'


def run(port, count):
    latency_us = []
    device = serial.Serial(baudrate=115200, timeout=0.02, write_timeout=1)
    try:
        # The H723 uses CDC readiness independently of DTR and line coding.
        device.port = port
        device.dtr = False
        device.open()
        proto = UartCommProto(device)
        proto.reset_input()
        proto.send_command(TIME_REQUEST, b'\x01\x00')
        proto.send_command(TIME_REQUEST, struct.pack('<BH', 2, 0x7131))
        for i in range(count):
            ident = 0x8000 + i
            start = time.monotonic_ns()
            proto.send_command(TIME_REQUEST, time_ping_payload(ident))
            reply = wait_for(proto, TIME_RESPONSE, None, 1.0)
            stop = time.monotonic_ns()
            version, echoed, rx, tx = struct.unpack('<BHQQ', reply)
            if (version, echoed) != (TIME_VERSION, ident) or not 0 < rx <= tx:
                raise ValueError(f'bad reply to ping {i}: version={version}, id={echoed}, rx={rx}, tx={tx}')
            latency_us.append((stop - start) // 1000)
    finally:
        device.close()
    ordered = sorted(latency_us)
    return dict(pings=count, median_us=statistics.median(ordered),
                p95_us=ordered[int((count - 1) * .95)], max_us=ordered[-1])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--port', required=True, help='CDC serial port')
    parser.add_argument('--uid', required=True, help='expected 24-digit USB serial')
    args = parser.parse_args()
    uid = args.uid.casefold()
    if len(uid) != 24 or any(c not in '0123456789abcdef' for c in uid):
        parser.error('--uid must be the expected 24-digit hexadecimal UID')
    port = next((p for p in list_ports.comports() if p.device.casefold() == args.port.casefold()), None)
    if port is None or (port.vid, port.pid) != VID_PID or (port.serial_number or '').casefold() != uid:
        parser.error('port does not match the expected H723 development VID/PID and UID')
    # Some Windows drivers omit the manufacturer/product fields in list_ports.
    # Verify the device-specific strings where the OS exposes them.
    if port.manufacturer and port.manufacturer != 'DriveLink' and port.manufacturer != 'Microsoft':
        parser.error(f'unexpected manufacturer {port.manufacturer!r}')
    if port.product and port.product != PRODUCT:
        parser.error(f'unexpected product {port.product!r}')
    print(json.dumps(run(port.device, 100)))


if __name__ == '__main__':
    main()
