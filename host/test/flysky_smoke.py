"""Verify the FlySky receiver through the CLI on vdev or a prepared bench board."""

import argparse
import json
import math
from pathlib import Path
from queue import Empty, Queue
import subprocess
import tempfile
from threading import Thread
import time
from typing import NamedTuple

from motor_smoke import Device, preflight


PATTERNS = {
    (925, 1040, 1160, 1270, 1390, 1500, 1630, 1760, 1900, 2110),
    (1750, 2010, 1890, 1720, 1560, 1430, 1310, 1180, 1040, 890),
}
DEFAULT = (1000, 1500, 2000)
ASYMMETRIC = (900, 1300, 2100)
DEFAULT_TIMEOUT_MS = 100
SAVED_TIMEOUT_MS = 500
LABEL = 'flysky_smoke'
CHANNELS = range(1, 11)
SIGNALS = ([f'ch{ch}.raw' for ch in CHANNELS] + [f'ch{ch}.normalized' for ch in CHANNELS]
           + ['sample.present', 'sample.fresh', 'sample.age_us'])


class Sample(NamedTuple):
    raw: tuple
    normalized: tuple
    present: bool
    fresh: bool
    age_us: int
    timestamp_us: int

    @property
    def received_us(self):
        return self.timestamp_us - self.age_us


def scale(raw, endpoints):
    minimum, center, maximum = endpoints
    span = center - minimum if raw < center else maximum - center
    return max(-1.0, min(1.0, (raw - center) / span))


def samples(cli, calibration, timeout_ms, virtual, count=12):
    command = [str(cli.cli_path), '--endpoint', cli.endpoint, '--json', 'sub-stream', '0', str(count)]
    result = subprocess.run(command, capture_output=True, text=True, timeout=15)
    assert result.returncode == 0, (command, result.stdout, result.stderr)
    envelopes = [json.loads(line) for line in result.stdout.splitlines()]
    assert len(envelopes) == count, result.stdout
    for envelope in envelopes:
        assert envelope['ok'], envelope
        frame = envelope['data']
        values = frame['typed_values']
        assert len(values) == len(SIGNALS), frame
        present, fresh, age_us = values[20:]
        sample = Sample(tuple(values[:10]), tuple(values[10:20]), present, fresh, age_us,
                        frame['timestamp_us'])
        assert type(present) is bool and type(fresh) is bool, sample
        if present:
            assert 0 <= age_us < 0xffffffff and fresh == (age_us < timeout_ms * 1000), sample
            assert not virtual or sample.raw in PATTERNS, ('unexpected or mixed receiver frame', sample)
            for index, (raw, normalized) in enumerate(zip(sample.raw, sample.normalized)):
                assert type(raw) is int and 0 <= raw <= 4095, sample
                expected = scale(raw, calibration if index == 0 else DEFAULT)
                assert math.isclose(normalized, expected, abs_tol=1e-6), (index + 1, expected, sample)
        else:
            assert not fresh and age_us == 0xffffffff, sample
        yield sample


def wait_live(cli, calibration, timeout_ms, virtual, channel=None):
    observed = set()
    deadline = time.monotonic() + (15 if channel else 6)
    while time.monotonic() < deadline:
        for sample in samples(cli, calibration, timeout_ms, virtual):
            if not sample.fresh:
                continue
            observed.add(sample.raw)
            if virtual:
                if observed == PATTERNS:
                    return
            elif channel is None:
                return
            else:
                changed = {ch for ch, column in enumerate(zip(*observed), 1) if max(column) - min(column) >= 50}
                assert changed <= {channel}, ('wrong channel moved', channel, changed)
                if changed:
                    return
    raise AssertionError(f'expected fresh receiver data (channel {channel}), saw {len(observed)} distinct frames')


def wait_stale(cli, calibration, timeout_ms, virtual, *, silent, extended=False):
    deadline = time.monotonic() + 6
    retained = None
    saw_stale = False
    saw_extended_fresh = False
    while time.monotonic() < deadline:
        for sample in samples(cli, calibration, timeout_ms, virtual):
            assert sample.present, ('lost the retained sample', sample)
            # On silent ticks the age and group timestamp share the tick clock.
            if silent and sample.age_us > 0:
                if retained is None:
                    retained = sample
                assert sample.received_us == retained.received_us, (retained, sample)
            if sample.fresh:
                assert not saw_stale, ('unexpected refresh while input was interrupted', sample)
                saw_extended_fresh |= sample.age_us >= DEFAULT_TIMEOUT_MS * 1000
            elif retained is None:
                retained = sample
            if retained is not None:
                assert sample.raw == retained.raw and sample.normalized == retained.normalized, (retained, sample)
                assert sample.age_us >= retained.age_us, (retained, sample)
            if not sample.fresh:
                if saw_stale:
                    assert not extended or saw_extended_fresh, 'expected a fresh sample beyond the original timeout'
                    return sample
                saw_stale = True
    raise AssertionError('receiver did not hold a stale sample')


def run(cli, uart, rx_pin, control=None):
    virtual = control is not None
    info, original, refs, settings = preflight(cli)
    assert info['firmware_version'].endswith('-vdev') == virtual, info
    assert cli('status')['arm_state'] == 0, 'requires a disarmed device'
    assert cli('groups')['entry_capacity'] >= len(SIGNALS), 'requires 23 entries in one subscription group'
    type_id = next(row['type'] for row in cli('types') if row['name'] == 'receiver.flysky')
    loop = next(row for row in info['loops'] if row['name'] == 'sensor' and not row['realtime'])
    items = {row['name']: row['id'] for row in cli('items', type_id)}

    if not virtual:
        input('Verify the bench checklist, disconnect the actuators and leave i-BUS input silent. Press Enter. ')

    def ref(name):
        return f'{type_id}:{instance}:{items[name]}'

    def configure_group():
        cli('sub-config', 0, loop['id'], 1, *(ref(name) for name in SIGNALS))

    def subscribe():
        receiver, = [row for row in cli('instances') if row['type'] == type_id and row['label'] == LABEL]
        assert receiver['instance'] == instance and receiver['loop'] == loop['id'], receiver
        configure_group()

    def set_virtual_input(mode):
        control(mode)
        # Take a new epoch so the stream cannot begin with a queued sample from the previous input mode.
        configure_group()

    def waiting(calibration, timeout_ms):
        for sample in samples(cli, calibration, timeout_ms, virtual, count=3):
            assert not sample.present, ('expected waiting before the first valid frame', sample)

    try:
        instance = cli('add', type_id, LABEL, loop['id'])['instance']
        cli('set', f'{ref("uart.port")}={uart}', f'{ref("uart.rx_pin")}={rx_pin}')
        cli.reboot()
        subscribe()
        waiting(DEFAULT, DEFAULT_TIMEOUT_MS)

        if virtual:
            set_virtual_input('stream')
            wait_live(cli, DEFAULT, DEFAULT_TIMEOUT_MS, virtual)
        else:
            input('Connect the verified i-BUS input and press Enter. ')
            for channel in CHANNELS:
                input(f'Press Enter, then move only the transmitter control for channel {channel}. ')
                wait_live(cli, DEFAULT, DEFAULT_TIMEOUT_MS, virtual, channel=channel)

        if virtual:
            set_virtual_input('pause')
            retained = wait_stale(cli, DEFAULT, DEFAULT_TIMEOUT_MS, virtual, silent=True)
            set_virtual_input('corrupt')
            assert wait_stale(cli, DEFAULT, DEFAULT_TIMEOUT_MS, virtual, silent=False).raw == retained.raw
            set_virtual_input('pause')
            after_corruption = wait_stale(cli, DEFAULT, DEFAULT_TIMEOUT_MS, virtual, silent=True)
            assert after_corruption.raw == retained.raw, (retained, after_corruption)
            assert after_corruption.received_us == retained.received_us, (retained, after_corruption)
            set_virtual_input('stream')
        else:
            input('Interrupt i-BUS input and press Enter. ')
            wait_stale(cli, DEFAULT, DEFAULT_TIMEOUT_MS, virtual, silent=True)
            input('Restore i-BUS input and press Enter. ')
        wait_live(cli, DEFAULT, DEFAULT_TIMEOUT_MS, virtual)

        fields = [ref(f'ch1.{name}') for name in ('center', 'below_center', 'above_center')]
        minimum, center, maximum = ASYMMETRIC
        expected_fields = [center, center - minimum, maximum - center]
        cli('action', ref('calibration_set'), 1, minimum, center, maximum)
        assert cli('get', *fields)['typed_values'] == expected_fields
        rejected = cli('action', ref('calibration_set'), 1, center, center, maximum, code=5)
        assert (rejected['result'], rejected['detail']) == (1, 10), rejected  # InvalidArgument/BadValue
        assert cli('get', *fields)['typed_values'] == expected_fields
        if virtual:
            wait_live(cli, ASYMMETRIC, DEFAULT_TIMEOUT_MS, virtual)

        timeout_ref = ref('timeout_ms')
        cli('set', f'{timeout_ref}={SAVED_TIMEOUT_MS}')
        if not virtual:
            input('Interrupt i-BUS input before reboot and press Enter. ')
        cli.reboot()
        assert cli('get', *fields, timeout_ref)['typed_values'] == [*expected_fields, SAVED_TIMEOUT_MS]
        subscribe()
        waiting(ASYMMETRIC, SAVED_TIMEOUT_MS)
        if virtual:
            set_virtual_input('stream')
        else:
            input('Restore i-BUS input and press Enter. ')
        wait_live(cli, ASYMMETRIC, SAVED_TIMEOUT_MS, virtual)
        if virtual:
            set_virtual_input('pause')
        else:
            input('Interrupt i-BUS input to verify expiry at the saved timeout and press Enter. ')
        wait_stale(cli, ASYMMETRIC, SAVED_TIMEOUT_MS, virtual, silent=True, extended=virtual)
        print('PASS FlySky discovery, 23 coherent signals, freshness and recovery, calibration and reboot persistence')
    finally:
        groups = cli('groups')['groups']
        if any(group['kind'] == 'subscription' and group['id'] == 0 and group['configured'] for group in groups):
            cli('sub-clear', 0)
        # Recover a staged instance even if ADD succeeded and its reply was lost.
        for row in cli('instances', 'pending'):
            if row['type'] == type_id and row['label'] == LABEL:
                cli('remove', type_id, row['instance'])
        cli.reboot()
        assert cli('instances') == original
        assert cli('get', *refs)['typed_values'] == settings
        assert not any(group['configured'] for group in cli('groups')['groups'])
        print('PASS FlySky smoke restored the original layout, settings and idle groups')


def virtual_smoke(cli_path, vdev):
    with tempfile.TemporaryDirectory(prefix='drivelink-flysky-') as directory:
        state = Path(directory)
        scenario = state / 'scenario.txt'
        with subprocess.Popen([vdev, '--port', '0', '--state', str(state), '--flysky-receiver',
                               '--scenario-file', str(scenario)], stdout=subprocess.PIPE,
                              stderr=subprocess.STDOUT, text=True) as process:
            output = Queue()

            def read_output():
                for line in process.stdout:
                    output.put(line.strip())
                output.put(None)

            def expect(prefix):
                try:
                    line = output.get(timeout=10)
                except Empty as exc:
                    raise RuntimeError(f'vdev did not print {prefix!r}') from exc
                assert line is not None and line.startswith(prefix), (prefix, line, process.poll())
                return line

            sequence = 0

            def control(mode):
                nonlocal sequence
                sequence += 1
                command = f'{sequence} flysky-{mode}'
                scenario.write_text(command + '\n', encoding='ascii')
                assert expect('SCENARIO ') == f'SCENARIO {command}'

            reader = Thread(target=read_output, daemon=True)
            reader.start()
            try:
                endpoint = expect('READY ')[6:]
                run(Device(cli_path, endpoint), 1, 4, control)
            finally:
                process.kill()
                process.wait(timeout=10)
                reader.join(timeout=10)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--cli', required=True)
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument('--vdev', help='path to drivelink-vdev for the automated check')
    mode.add_argument('--endpoint', help='direct serial:// endpoint for the physical bench check')
    parser.add_argument('--uart', type=int, choices=range(3))
    parser.add_argument('--rx-pin', type=int, metavar='GPIO')
    args = parser.parse_args()
    if args.vdev:
        if args.uart is not None or args.rx_pin is not None:
            parser.error('--uart and --rx-pin require a physical endpoint')
        virtual_smoke(args.cli, args.vdev)
    else:
        if not args.endpoint.startswith('serial://') or args.uart is None or args.rx_pin is None:
            parser.error('physical mode requires a serial:// endpoint, --uart and --rx-pin')
        if not 0 <= args.rx_pin <= 48:
            parser.error('--rx-pin must be between 0 and 48')
        run(Device(args.cli, args.endpoint), args.uart, args.rx_pin)
