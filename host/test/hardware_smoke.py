"""CLI smoke against main firmware on a bare ESP32. Temporary mocks only.

Refuses pending edits and restores the original configured layout and system
params. Never factory-resets or creates real motor or IMU instances.
"""
import argparse
import json
from pathlib import Path
import time

from bench import Device, as_endpoint, preflight, preserve_layout


def run(cli_path, endpoint, *, stack_wait=0, report=None):
    cli = Device(cli_path, endpoint)
    original_info, snapshot = preflight(cli, extra_refs=('0:0:3',), allow_existing_layout=True)
    original_layout = snapshot.instances
    rate_refs = [f"5:{loop['id']}:1" for loop in original_info['loops']] + ['0:0:3']
    settings = dict(zip(snapshot.refs, snapshot.values, strict=True))
    original_rates = [settings[ref] for ref in rate_refs]
    assert len(cli('types')) >= 4
    for t in (0, 112, 113, 114):
        assert cli('items', str(t))
    assert cli('codes')
    # Unique labels allow a board with an existing mock layout.
    prefix = 'c' + format(int(time.time()) & 0xFFFFFF, 'x')
    mock = [(112, prefix + 'm'), (113, prefix + 'e'), (114, prefix + 'i')]
    snapshot.temporary = [*mock, (5, prefix + 'l'), (114, prefix + 'j')]
    with preserve_layout(cli, original_info, snapshot, message='PASS original layout and rates restored'):
        motor, encoder, imu = [cli('add', kind, label)['instance'] for kind, label in mock]
        extra_loop = cli('add', 5, prefix + 'l')['instance']
        assert cli('set', f'5:{extra_loop}:1=250')['pending_reboot']
        cli('add', 114, prefix + 'j', extra_loop)
        wiring = (112 << 8) | motor
        assert cli('set', f'113:{encoder}:1={wiring}')['pending_reboot']
        assert len(cli('instances', 'pending')) == len(original_layout) + 5
        cli.reboot()
        assert len(cli('instances')) == len(original_layout) + 5
        target_rate = 500 if original_rates[0] != 500 else 1000
        assert cli('set', f'{rate_refs[0]}={target_rate}')['typed_values'] == [target_rate]
        cli.reboot()
        assert cli('get', rate_refs[0])['typed_values'] == [target_rate]
        cli('action', f'112:{motor}:768', '0.5'); time.sleep(.15)
        assert cli('action', f'112:{motor}:768', '0.5')['typed_values'][0] == 0
        assert cli('action', f'113:{encoder}:768')['typed_values'][0] == 0
        assert cli('action', f'112:{motor}:769', '--blob', '6563686f')['blob_hex'] == '6563686f'
        cli('action', f'114:{imu}:768'); cli('action', f'114:{imu}:769')
        info = cli('info')
        assert next(l for l in info['loops'] if l['id'] == extra_loop)['rate_hz'] == 250
        status = cli('status')
        assert status['msg_type'] == 128
        assert {e['loop_id'] for e in status['overruns']} == {l['id'] for l in info['loops']}
        diagnostics = cli('diag-info'); cli('diag-entries')
        cli('bench-crash', code=5)
        if stack_wait:
            time.sleep(stack_wait)
        print('PASS CLI serial discovery, descriptors, layout, typed params, SAVE/reboot/reload, actions, status and diag')
    if report:
        restored = cli('instances')
        Path(report).write_text(json.dumps({'info': original_info, 'original_layout': original_layout, 'original_rates': original_rates, 'diagnostics': diagnostics, 'restored': restored, 'pass': True}, indent=2))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--cli', required=True)
    ap.add_argument('--port', default='COM3')
    ap.add_argument('--report')
    ap.add_argument('--stack-wait', type=float, default=0, help='Hold temporary loop layout for console stack sampling')
    args = ap.parse_args()
    run(args.cli, as_endpoint(args.port), stack_wait=args.stack_wait, report=args.report)


if __name__ == '__main__':
    main()
