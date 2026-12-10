"""H1c identity workflow on vdev or a bare board, with restored name/layout.

Requires saved clean settings, idle groups and a disarmed normal device.
Optional async_probe checks rename while armed with a temporary mock actuator.
"""
import argparse
from pathlib import Path
import subprocess
import sys

from bench import Device, Vdev, wait_until

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'firmware/test/uart_comm'))
from protocol import CORE_PROTOCOL_VERSION

def run(cli, endpoint, probe=None, expected_id=None):
    command = Device(cli, endpoint)

    def dirty(expected):
        # CH343 can deliver queued frames. Poll the flag without treating
        # host delivery time as device timing.
        wait_until(lambda: bool(command('status')['flags'] & 8) == expected,
                   ('dirty state', expected), timeout=10, interval=.1)

    original = command.connect()
    assert original['protocol_version'] == CORE_PROTOCOL_VERSION
    assert 1 <= len(bytes.fromhex(original['device_id'])) <= 16
    if expected_id:
        assert original['device_id'] == expected_id
    assert not original['flags'] & 11, 'requires clean valid normal layout'
    assert not command('status')['flags'] & 8, 'requires saved settings'
    assert command('status')['arm_state'] == 0, 'requires disarmed device'
    assert all(not g['configured'] for g in command('groups')['groups']), 'requires idle groups'
    layout = command('instances')
    mock = None
    try:
        for name in ('sixteenbytes1234', 'base \u00e9', '\U0001f697' * 4, ''):
            assert command('name', name)['name'] == name
            current = command('info')
            assert current['device_id'] == original['device_id'] and current['name'] == name
            dirty(True)
        command('name', 'saved identity'); command('save')
        dirty(False)
        assert command.reboot(save=False)['name'] == 'saved identity'
        command('name', 'unsaved')
        assert command.reboot(save=False)['name'] == 'saved identity'
        command('name', 'revert me'); command('revert')
        assert command('name')['name'] == 'saved identity'
        command('name', 'x' * 17, code=2)
        command('name', 'bad\nname', code=2)
        assert command('name')['name'] == 'saved identity'
        if probe:
            mock = command('add', '112', 'identity_mock')['instance']
            command('save'); command.reboot(save=False)
            result = subprocess.run([probe, endpoint], capture_output=True, encoding='utf-8', timeout=45)
            assert result.returncode == 0, (result.stdout, result.stderr)
            print(result.stdout, end='')
        print('PASS identity, byte limits, Unicode, SAVE/reboot, unsaved reboot and REVERT', flush=True)
    finally:
        command('disarm')
        if mock is not None:
            command('remove', '112', str(mock))
        command('name', original['name']); command('save')
        restored = command.reboot(save=False)
        assert command('instances') == layout
        assert restored['name'] == original['name'] and restored['device_id'] == original['device_id']
        dirty(False)
        assert command('status')['arm_state'] == 0
        assert all(not g['configured'] for g in command('groups')['groups'])
        print('PASS original identity/layout restored, disarmed with idle groups', flush=True)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--cli', required=True)
    ap.add_argument('--endpoint')
    ap.add_argument('--vdev')
    ap.add_argument('--probe')
    args = ap.parse_args()
    assert bool(args.endpoint) != bool(args.vdev), 'supply --endpoint or --vdev'
    if args.endpoint:
        run(args.cli, args.endpoint, args.probe)
    else:
        with Vdev(args.vdev, '--device-id', '02444c010203') as vdev:
            run(args.cli, vdev.endpoint, args.probe, '02444c010203')


if __name__ == '__main__':
    main()
