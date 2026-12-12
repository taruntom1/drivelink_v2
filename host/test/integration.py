"""Drive the shipped CLI against a separate vdev process; no hardware needed."""
import argparse
import binascii
import json
import os
from pathlib import Path
import socket
import struct
import subprocess
import sys
import time

from bench import Device, Vdev

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'firmware/test/uart_comm'))
from protocol import CORE_PROTOCOL_VERSION


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--cli', required=True)
    ap.add_argument('--vdev', required=True)
    args = ap.parse_args()
    with Vdev(args.vdev, '--board', 'weact_mini_stm32h723') as vdev:
        cli = Device(args.cli, vdev.endpoint)
        info = cli('info')
        assert (info['mcu_kind'], info['board_id'], info['core_count'], info['link_transport']) == (3, 4, 1, 2)
        assert info['hwcaps_hash'] and len(info['device_id']) == 24
        advertised = {item['name'] for item in cli('types')}
        assert {'system', 'loop', 'actuator.mock'} <= advertised and 'bus.i2c' not in advertised
        assert cli('get', '5:0:3')['typed_values'] == [0]
        assert cli('set', '5:0:3=1', code=5)['detail'] == 62
        assert cli('set', '0:0:49=42', code=5)['detail'] == 63
        assert not cli('info')['flags'] & 1
    with Vdev(args.vdev) as vdev:
        cli = Device(args.cli, vdev.endpoint)
        info = cli('info')
        assert info['max_payload'] == 1024
        assert (info['mcu_kind'], info['board_id'], info['core_count'], info['link_transport']) == (1, 1, 2, 1)
        assert len(info['device_id']) == 12
        expected_version = os.environ.get('DRIVELINK_EXPECTED_VDEV_VERSION')
        if expected_version:
            assert info['firmware_version'] == expected_version, (info['firmware_version'], expected_version)
        expected_build_id = os.environ.get('DRIVELINK_EXPECTED_VDEV_BUILD_ID')
        if expected_build_id:
            elf_sha256 = cli('ota-status')['elf_sha256']
            assert elf_sha256.lower().startswith(expected_build_id.lower()), (elf_sha256, expected_build_id)
        ping=cli('time-ping')['samples'][0]
        assert ping['accepted'] and ping['esp_tx_us'] >= ping['esp_rx_us']
        human_time = subprocess.run(cli.argv('time-ping', json_mode=False),
                                    capture_output=True, text=True, timeout=10, check=True)
        assert 'samples' in human_time.stdout and 'mapped_' not in human_time.stdout and 'mapping_' not in human_time.stdout
        assert len(cli('time-sync','1')['samples']) >= 3
        sys.path.insert(0, str(Path(__file__).resolve().parents[2]/'firmware/test/uart_comm'))
        from protocol import encode_frame, UartCommProto
        # Invalid pings are dropped; the first time reply must be the valid
        # one, and scanning its CRC proves the queued TX patch was finalized.
        address,port=cli.endpoint[6:].rsplit(':',1)
        with socket.create_connection((address,int(port)), timeout=3) as raw:
            raw.sendall(encode_frame(2,b'\x01')+encode_frame(2,struct.pack('<BH',2,77))+
                        encode_frame(2,struct.pack('<BH',1,78)))
            class Wire:
                in_waiting=0
                def read(self, n):
                    return raw.recv(n)
            decoder=UartCommProto(Wire())
            deadline=time.monotonic()+3
            while time.monotonic()<deadline:
                kind,payload=decoder.read_frame(max(.01,deadline-time.monotonic()))
                if kind==0x42:
                    version,ident,rx,tx=struct.unpack('<BHQQ',payload)
                    assert (version,ident)==(1,78) and tx>=rx
                    break
            else:
                raise AssertionError('no valid time reply after invalid requests')
        rejected=next(e for e in cli('diag-entries') if e['source']==4 and e['code']==0x106)
        assert rejected['count']>=2, rejected
        time_check = subprocess.run([sys.executable, str(Path(__file__).with_name('time_smoke.py')),
            '--cli', args.cli, '--endpoint', cli.endpoint, '--duration', '1', '--warmup-only', '--traffic',
            '--report', str(vdev.state/'time-dry-run.json')], capture_output=True, text=True, timeout=25)
        assert time_check.returncode == 0, (time_check.stdout, time_check.stderr)
        print(time_check.stdout, end='')
        assert len(cli('types')) >= 4
        for type_ in ('0', '112', '113', '114'):
            assert cli('items', type_)
        assert cli('codes')
        assert len(cli('instances')) == 2
        motor = cli('add', '112', 'motor')['instance']
        encoder = cli('add', '113', 'encoder')['instance']
        imu = cli('add', '114', 'imu')['instance']
        assert len(cli('instances', 'pending')) == 5
        wiring = (112 << 8) | motor
        assert cli('set', f'113:{encoder}:1={wiring}')['pending_reboot']
        cli('save'); cli.reboot(save=False)
        assert len(cli('instances')) == 5
        assert cli('get', '5:0:1')['typed_values'] == [1000]
        assert cli('set', '5:0:1=500')['typed_values'] == [500]
        cli('save')
        result = cli('action', f'112:{motor}:768', '0.5')
        time.sleep(.1)
        assert cli('action', f'112:{motor}:768', '0.5')['typed_values'][0] == 0
        assert cli('action', f'112:{motor}:769', '--blob', '616263')['blob_hex'] == '616263'
        assert cli('status')['msg_type'] == 128
        # Groups persist across sessions, but never across device reboots.
        assert cli('groups')['subscription_capacity'] == 8
        sub = cli('sub-config', '0', '0', '2', f'112:{motor}:256', f'112:{motor}:512')
        assert sub == {'epoch': 1, 'channel': 129}
        sample = cli('sub-stream', '0')
        assert len(sample['typed_values']) == 2 and sample['epoch'] == 1
        cli('sub-config', '1', '1', '1', f'114:{imu}:256')
        assert cli('sub-stream', '1')['typed_values'][0] != 0
        cli('sub-config', '2', '0', '1', '5:1:256', code=5)
        cli('cmd-config', '0', '0', f'112:{motor}:256', code=5)  # signals cannot be commanded
        command = cli('cmd-config', '0', '0', f'112:{motor}:512')
        assert command == {'epoch': 1, 'channel': 160}
        cli('cmd-config', '1', '0', f'112:{motor}:512', code=5)  # one writer per input
        cli('cmd-send', '0', '65535', '1.0')
        cli('cmd-send', '0', '0')  # keepalive
        cli('cmd-send', '0', '1', 'NaN', code=2)
        # F4a never arms: the command above must not alter the mock input.
        assert cli('sub-stream', '0')['typed_values'][1] == 0.0
        assert cli('get', '0:0:16', '0:0:17', '0:0:18', '0:0:19', '0:0:20')['typed_values'] == [4,16,8,8,64]
        assert cli('set', '0:0:16=1', code=5)['detail'] == 30  # Capacity: the layout has more loops
        # Desktop scheduling needs a wider stall window than a 1 kHz board.
        cli('set', '5:0:1=100', '0:0:4=1000')
        assert cli('cmd-run', '0', '20', '8', '0.6')['sent'] == 8
        assert cli('status')['arm_state'] == 0
        assert cli('sub-stream', '0')['typed_values'][0] > 0
        assert cli('keepalive', '0', '20', '2')['sent'] == 2
        csv = subprocess.run(cli.argv('sub-csv', 0, 3, json_mode=False), capture_output=True, text=True, timeout=10)
        assert csv.returncode == 0 and csv.stdout.splitlines()[0].startswith('timestamp_us,counter,112:')
        assert len(csv.stdout.splitlines()) == 4
        cli('action', f'112:{motor}:770', 'false', 'true')
        assert cli('arm', code=5)['detail'] == 39
        cli('action', f'112:{motor}:770', 'false', 'false')
        cli('arm')
        cli('save', code=5); cli('cmd-clear', '0', code=5)
        cli('set', '0:0:4=50', code=5)
        cli('action', f'112:{motor}:769', code=5)
        cli('action', f'112:{motor}:770', 'true', 'true')
        assert cli('status')['arm_state'] == 2
        assert cli('arm', code=5)['detail'] == 38
        assert cli('ack-fault', code=5)['detail'] == 43
        cli('diag-clear')
        assert cli('ack-fault', code=5)['detail'] == 43
        cli('action', f'112:{motor}:770', 'true', 'false')
        assert cli('arm', code=5)['detail'] == 38
        cli('ack-fault'); cli('arm'); cli('disarm')
        assert cli('status')['arm_state'] == 0
        cli('set', '0:0:4=50'); cli('arm'); time.sleep(.15)
        arm_status = cli('status')
        assert arm_status['arm_state'] == 0 and arm_status['last_disarm_reason'] == 2
        cli('arm'); cli('disarm')  # no ACK is needed after the watchdog
        cli('set', '5:0:1=500', '0:0:4=200')
        cli('bench-stall', '0', '10', code=5)
        assert cli('sub-enable', '0', 'false')['epoch'] == 2
        assert cli('sub-enable', '0', 'true')['epoch'] == 3
        assert cli('sub-stream', '0')['epoch'] == 3
        cli('sub-clear', '0'); cli('sub-clear', '1'); cli('cmd-clear', '0')
        cli('diag-info'); cli('diag-entries'); cli('diag-clear')
        cli('set', '5:0:1=NaN', code=2)
        cli('bench-crash', code=5)
        human = subprocess.run(cli.argv('info', json_mode=False), capture_output=True, text=True, timeout=20)
        assert human.returncode == 0 and f'protocol_version: {CORE_PROTOCOL_VERSION}' in human.stdout
        # External process restarts load config, not just Core reconstruction.
        cli.endpoint = vdev.restart()
        assert len(cli('instances')) == 5
        assert cli('get', '5:0:1')['typed_values'] == [500]
        assert all(not group['configured'] for group in cli('groups')['groups'])
        # Commit one new-generation instance blob, then interrupt SAVE.
        # Reopening must still load the previous complete generation.
        cli.endpoint = vdev.restart('--fail-writes-after', '1')
        cli('set', '5:0:1=600'); cli('save', code=5)
        # Three consecutive unclean exits enter safe mode. Nothing is created.
        cli.endpoint = vdev.restart()
        assert cli('info')['flags'] & 8
        assert cli('info')['running_instances'] == 0
        assert cli('info')['loops'] == []
        assert cli('status')['overruns'] == []
        assert len(cli('instances')) == 5
        assert cli('get', '5:0:1')['typed_values'] == [500]
        cli('exit-safe-mode')
        assert cli('info')['running_instances'] == 5
        assert not cli('info')['flags'] & 8
        cli('remove', '113', str(encoder)); cli('remove', '112', str(motor)); cli('remove', '114', str(imu))
        cli('save'); cli.reboot(save=False); assert len(cli('instances')) == 2
        # A second process cannot share the persistent state directory.
        other = subprocess.run(vdev.argv(), capture_output=True, text=True, timeout=10)
        assert other.returncode != 0 and 'already in use' in other.stderr
        if os.name != 'nt':
            assert vdev.stop(graceful=True) == 0
            cli.endpoint = vdev.restart('--pty')
            assert cli('info')['protocol_version'] == CORE_PROTOCOL_VERSION
            assert cli('time-ping')['samples'][0]['accepted']
            assert cli('diag-info')['reset_reason'] == 0
            cli('set', '0:0:3=100')
            # More than the PTY's kernel buffer: no external reader must
            # not permanently destroy the master or its published path.
            time.sleep(15)
            # Submit REBOOT without draining the filled slave. Its reply
            # deadline must cancel the effect and recover the same PTY,
            # rather than close the published path or run a stale handler.
            payload = bytes((CORE_PROTOCOL_VERSION, 201, 1, 8))
            header = bytes((1, len(payload), 0))
            crc = 0
            for byte in header:
                crc ^= byte
                for _ in range(8):
                    crc = ((crc << 1) ^ (0x07 if crc & 0x80 else 0)) & 255
            body = header + bytes((crc,)) + payload
            frame = b'\xaa\xaa\xaa' + body + binascii.crc_hqx(body, 0xffff).to_bytes(2, 'little')
            fd = os.open(cli.endpoint[9:], os.O_WRONLY | os.O_NOCTTY | os.O_NONBLOCK)
            try:
                assert os.write(fd, frame) == len(frame)
                time.sleep(3)
            finally:
                os.close(fd)
            assert cli('info')['protocol_version'] == CORE_PROTOCOL_VERSION
            assert cli('get', '0:0:3')['typed_values'] == [100], 'undrained REBOOT must be cancelled'
            cli('save'); cli.reboot(save=False); assert len(cli('instances')) == 2
        # A loop is an ordinary instance; its id is preserved on the wire
        # and across both protocol reboots and external process restarts.
        extra = cli('add', '5', 'third')['instance']
        assert cli('set', f'5:{extra}:2=true', f'5:{extra}:3=1')['pending_reboot']
        assert cli('set', f'5:{extra}:1=250')['pending_reboot']
        motor = cli('add', '112', 'third_motor', str(extra))['instance']
        cli('remove', '5', str(extra), code=5)
        cli('save'); cli.reboot(save=False)
        loops = cli('info')['loops']
        assert len(loops) == 3 and next(l for l in loops if l['id'] == extra)['realtime']
        assert {e['loop_id'] for e in cli('status')['overruns']} == {0, 1, extra}
        assert cli('get', f'5:{extra}:1')['typed_values'] == [250]
        cli('set', f'5:{extra}:1=400'); cli('save'); cli.reboot(save=False)
        assert cli('get', f'5:{extra}:1')['typed_values'] == [400]
        cli('remove', '112', str(motor)); cli('remove', '5', str(extra))
        cli('save'); cli.reboot(save=False); assert len(cli('instances')) == 2
        # Source params and their generated signals are discovered through
        # ordinary item descriptors; both same-loop and cross-loop samples
        # stream through the existing subscription family.
        items = {item['name']: item for item in cli('items', '115')}
        assert items['feedback']['is_source'] and items['feedback']['flags'] & 128
        assert items['feedback.value']['value_type'] == 5
        assert items['feedback.age_us']['value_type'] == 3
        assert cli('get', '0:0:21')['typed_values'] == [32]
        feedback = cli('add', '113', 'source_feedback', '0')['instance']
        imu = cli('add', '114', 'source_imu', '1')['instance']
        fusion = cli('add', '115', 'fusion', '0')['instance']
        feedback_ref = (113 << 24) | (feedback << 16) | 256
        imu_ref = (114 << 24) | (imu << 16) | 256
        assert cli('set', f'115:{fusion}:1={feedback_ref}', f'115:{fusion}:2={imu_ref}')['pending_reboot']
        cli('remove', '114', str(imu), code=5)
        cli('save'); cli.reboot(save=False)
        assert cli('get', f'115:{fusion}:1', f'115:{fusion}:2')['typed_values'] == [feedback_ref, imu_ref]
        cli('sub-config', '0', '0', '10', *(f'115:{fusion}:{i}' for i in range(256,261)))
        sample = cli('sub-stream', '0')['typed_values']
        assert sample[1] == 0 and 0 <= sample[3] < 4294967295
        assert abs(sample[4] - (sample[0]+sample[2])) < 1e-5
        cli('cmd-config', '0', '0')
        cli('arm'); cli('disarm')
        assert cli('sub-stream', '0')['typed_values'][3] < 4294967295
        cli('cmd-clear', '0')
        cli('sub-clear', '0')
        cli('set', f'115:{fusion}:2=0'); cli('save'); cli.reboot(save=False)
        cli('sub-config', '0', '0', '10', f'115:{fusion}:259')
        assert cli('sub-stream', '0')['typed_values'] == [4294967295]
        cli('sub-clear', '0'); cli('remove', '115', str(fusion))
        cli('remove', '113', str(feedback)); cli('remove', '114', str(imu))
        cli('save'); cli.reboot(save=False); assert len(cli('instances')) == 2
        from motor_smoke import run as motor_smoke
        from loop_affinity_smoke import run as loop_affinity_smoke
        loop_affinity_smoke(args.cli, cli.endpoint)
        from imu_smoke import run as imu_smoke
        imu_smoke(args.cli, cli.endpoint)
        from capture_smoke import run as capture_smoke
        capture_smoke(args.cli, cli.endpoint, loop_rate=200)
        from testgen_smoke import run as testgen_smoke
        testgen_smoke(args.cli, cli.endpoint, loop_rate=50, flash_write=True)
        from ota_smoke import simulated as ota_smoke
        ota_smoke(args.cli, cli.endpoint)
        # A reboot_required system setting (test-only), over this transport:
        # staged, unsaved at a crash, then saved and rebooted.
        transport = ('--pty',) if cli.endpoint.startswith('serial://') else ()
        cli.endpoint = vdev.restart('--test-setting', *transport)
        setting = '0:0:32512'
        staged = cli('set', f'{setting}=25')
        assert staged['pending_reboot'] and staged['typed_values'] == [25], staged
        assert cli('get', setting)['typed_values'] == [10]
        assert cli('get-pending', setting)['typed_values'] == [25]
        assert cli('info')['flags'] & 1
        cli.endpoint = vdev.restart('--test-setting', *transport)
        assert cli('get-pending', setting)['typed_values'] == [10]
        cli('set', f'{setting}=25'); cli('save')
        assert cli('get', setting)['typed_values'] == [10]
        cli.reboot(save=False)
        assert cli('get', setting)['typed_values'] == [25]
        assert cli('get-pending', setting)['typed_values'] == [25]
        assert not cli('info')['flags'] & 1
        # The limits are settings too: they size the next boot. The diag
        # timing is live.
        assert cli('set', '0:0:16=6', '0:0:18=12', '0:0:23=64')['pending_reboot']
        assert not cli('set', '0:0:33=50')['pending_reboot']
        cli('save'); cli.reboot(save=False)
        assert cli('get', '0:0:16', '0:0:18', '0:0:23', '0:0:33')['typed_values'] == [6, 12, 64, 50]
        assert cli('groups')['subscription_capacity'] == 12
        assert cli('info')['capture_capacity'] == 64 * 1024
        cli('set', '0:0:16=4', '0:0:18=8', '0:0:23=4096'); cli('set', '0:0:33=20')
        cli('save'); cli.reboot(save=False)
        cli.reboot(save=False) # a clean reset: the process kills above count as crashes
        # The loop-stall scenario needs the bench stall: restart the same
        # state with --allow-crash, on the same transport.
        cli.endpoint = vdev.restart('--allow-crash', *(('--pty',) if cli.endpoint.startswith('serial://') else ()))
        motor_smoke(args.cli, cli.endpoint, stall_ms=2000)
        # The vdev has no pins: the real-module path refuses before any
        # change, whether the endpoint is TCP or (on Linux) a serial PTY.
        refused = subprocess.run([sys.executable, str(Path(__file__).with_name('motor_smoke.py')), '--cli', str(args.cli),
                                  '--endpoint', cli.endpoint, '--modules', 'real', '--no-motor', '--pwm-pin', '4',
                                  '--dir-pin', '5', '--enc-a', '6', '--enc-b', '7'],
                                 capture_output=True, text=True, timeout=30)
        assert refused.returncode in (1, 2) and 'no configuration was changed' in refused.stderr, refused
        assert 'Traceback' not in refused.stderr and 'PASS' not in refused.stdout, refused
        assert cli('types') and len(cli('instances')) == 2
        print('PASS CLI discovery, typed params, actions, status, diag, persistence, failed SAVE, crash recovery, locking and transports')


if __name__ == '__main__':
    main()
