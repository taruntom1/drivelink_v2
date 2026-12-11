"""F9 shared OTA campaign: vdev or bare board, no motor/IMU needed.

Hardware requires the reviewed F9 partition table/baseline already installed
over UART, plus its application .bin and a distinguishable IDF-built candidate.
Synthetic images in simulated() are for vdev only and must NEVER be flashed.
The final step restores the baseline via OTA and confirms it. On failure the
script reports the current state and leaves explicit recovery commands.
"""
import argparse
import hashlib
from pathlib import Path
import struct
import sys
import tempfile
import time

from bench import Device, is_vdev

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'firmware/test/uart_comm'))
from protocol import CORE_PROTOCOL_VERSION
# vdev reports the root VERSION with the -vdev marker (host/vdev/CMakeLists.txt).
VDEV_VERSION = (Path(__file__).resolve().parents[2] / 'VERSION').read_text(encoding='utf-8').strip() + '-vdev'


OTA_WRITE_TIMEOUT = 360


class OtaDevice(Device):
    def reboot(self, save=False, *, probe='ota-status'):
        # The OTA campaign and proxy checks need the running image identity
        # after reboot. A second REBOOT would roll back an unconfirmed image.
        return super().reboot(save=save, probe=probe)


def identity(image):
    data = Path(image).read_bytes()
    assert len(data) >= 288 and data[0] == 0xe9 and struct.unpack_from('<H', data, 12)[0] == 9
    assert struct.unpack_from('<I', data, 32)[0] == 0xabcd5432
    assert data[288:298] == b'DLAPP\0\r\n\x01\x01'
    assert data[344:376] == data[176:208]
    return data, data[344:376].hex()


def run(cli_path, endpoint, baseline, candidate, stack_wait=0):
    cli = OtaDevice(cli_path, endpoint)
    original = cli('instances')
    assert all(x['type'] == 5 for x in original), 'requires a loops-only bare-board layout'
    info = cli('info')
    assert info['protocol_version'] == CORE_PROTOCOL_VERSION and not (info['flags'] & 9), info
    refs = [f"5:{loop['id']}:1" for loop in info['loops']] + ['0:0:3', '0:0:4']
    settings = cli('get', *refs)['values']
    a, hash_a = identity(baseline)
    b, hash_b = identity(candidate)
    assert hash_a != hash_b, 'baseline and candidate must have different ELF build hashes'
    start = cli('ota-status')
    assert start['state'] == 0 and not start['pending_confirm'] and start['elf_sha256'] == hash_a, start
    assert cli('arm', code=5)['detail'] == 41, 'requires no command group or active fault'
    try:
        # Explicit retry and rejection contracts on the actual production ops.
        digest = hashlib.sha256(b).hexdigest()
        assert cli('ota-begin', len(b), digest)['offset'] == 0
        assert cli('arm', code=5)['detail'] == 47
        assert cli('ota-write', 0, b[:512].hex(), timeout=OTA_WRITE_TIMEOUT)['offset'] == 512
        assert cli('ota-write', 0, b[:512].hex(), timeout=OTA_WRITE_TIMEOUT)['offset'] == 512
        changed = bytes((b[0] ^ 1,)) + b[1:512]
        assert cli('ota-write', 0, changed.hex(), code=5, timeout=OTA_WRITE_TIMEOUT)['detail'] == 49
        assert cli('ota-write', 600, b[:32].hex(), code=5, timeout=OTA_WRITE_TIMEOUT)['detail'] == 49
        assert cli('ota-finish', code=5)['detail'] == 46
        cli('ota-abort')
        # A reset during a partial upload must keep the confirmed app.
        cli('ota-begin', len(b), digest); cli('ota-write', 0, b[:512].hex(), timeout=OTA_WRITE_TIMEOUT)
        partial = cli.reboot()
        assert partial['elf_sha256'] == hash_a and not partial['pending_confirm'] and partial['state'] == 0, partial
        wrong_board = bytearray(b[:512])
        wrong_board[298] ^= 0x80
        cli('ota-begin', len(wrong_board), hashlib.sha256(wrong_board).hexdigest())
        cli('ota-write', 0, wrong_board.hex(), timeout=OTA_WRITE_TIMEOUT)
        assert cli('ota-finish', code=5)['detail'] == 51
        rejected = cli('ota-status')
        assert rejected['boot_slot'] == rejected['running_slot'] and rejected['elf_sha256'] == hash_a, rejected
        cli('ota-abort')
        cli('ota-begin', 512, '00' * 32); cli('ota-write', 0, b[:512].hex(), timeout=OTA_WRITE_TIMEOUT)
        assert cli('ota-finish', code=5)['detail'] == 50
        cli('ota-abort')
        assert cli('ota-status')['boot_slot'] == start['running_slot']

        ready = cli('ota-upload', candidate, '--upload-only', timeout=OTA_WRITE_TIMEOUT)
        assert ready['state'] == 2 and ready['boot_slot'] == start['running_slot'], ready
        if stack_wait:
            # Let the normal console logger observe the config task's deepest
            # OTA stack before a reboot discards its high-water mark.
            time.sleep(stack_wait)
        assert cli('arm', code=5)['detail'] == 47
        cli('ota-abort')
        aborted = cli.reboot()
        assert aborted['elf_sha256'] == hash_a and not aborted['pending_confirm'], aborted

        confirmed = cli('ota-upload', candidate, timeout=OTA_WRITE_TIMEOUT)
        assert confirmed['confirmed'] and confirmed['elf_sha256'] == hash_b, confirmed
        if is_vdev(info):
            assert is_vdev(cli('info')), 'OTA must preserve simulator identity for hardware preflights'
        assert cli.reboot()['elf_sha256'] == hash_b
        pending = cli('ota-upload', baseline, '--no-confirm', '--window', 1, timeout=OTA_WRITE_TIMEOUT)
        assert pending['pending_confirm'] and pending['elf_sha256'] == hash_a, pending
        assert cli('arm', code=5)['detail'] == 48
        assert cli('ota-abort', code=5)['detail'] == 48
        rollback = cli.reboot()
        assert rollback['elf_sha256'] == hash_b and not rollback['pending_confirm'], rollback
        restored = cli('ota-upload', baseline, timeout=OTA_WRITE_TIMEOUT)
        assert restored['confirmed'] and restored['elf_sha256'] == hash_a, restored
        assert cli('instances') == original
        assert cli('get', *refs)['values'] == settings
        assert cli('arm', code=5)['detail'] == 41
        print('PASS OTA duplicate/conflict/gap/hash checks, partial reset, FINISH/ABORT, confirmed boot, rollback, NVS and baseline restoration', flush=True)
    except Exception:
        try:
            state = cli('ota-status')
            print(f'OTA failed; current state: {state}', flush=True)
            if not state['pending_confirm']:
                cli('ota-abort')
        except Exception as error:
            print(f'OTA cleanup uncertain: {error}', flush=True)
        print('Recovery: inspect ota-status; ota-abort before reboot, or reboot an unconfirmed candidate to roll back. Restore normal with tools/bench_fw.py normal.', flush=True)
        raise


def simulated(cli_path, endpoint):
    """Same campaign with structurally valid non-executable native fixtures."""
    info = OtaDevice(cli_path, endpoint)('info')
    assert info['firmware_version'] == VDEV_VERSION, 'synthetic images require a fresh vdev baseline'
    def fixture(seed):
        data = bytearray(4176)
        data[0] = 0xe9; data[1] = 1; data[12] = 9; data[23] = 1
        struct.pack_into('<II', data, 24, 0x3c000020, 4096)
        struct.pack_into('<I', data, 32, 0xabcd5432)
        data[48:64] = b'native-candidate'
        data[176:208] = bytes((seed + i) & 255 for i in range(32))
        data[288:298] = b'DLAPP\0\r\n\x01\x01'
        struct.pack_into('<HI', data, 298, info['board_id'], info['hwcaps_hash'])
        data[304:336] = data[48:80]
        data[336:344] = data[176:184]
        data[344:376] = data[176:208]
        checksum = 0xef
        for value in data[32:4128]:
            checksum ^= value
        data[4143] = checksum
        data[4144:] = hashlib.sha256(data[:4144]).digest()
        return data
    with tempfile.TemporaryDirectory(prefix='ota-fixtures-') as folder:
        # Exercise the real CLI file-open boundary outside Windows ANSI paths.
        unicode_dir = Path(folder) / '\u00e9-\U0001f697'
        unicode_dir.mkdir()
        baseline, candidate = Path(folder) / 'native-a.bin', unicode_dir / 'firmw\u00e9.bin'
        baseline.write_bytes(fixture(11)); candidate.write_bytes(fixture(77))
        OtaDevice(cli_path, endpoint)('ota-upload', baseline, timeout=OTA_WRITE_TIMEOUT)
        run(cli_path, endpoint, baseline, candidate)
        if endpoint.startswith('tcp://'):
            from ota_cli_failure import check, pipeline_reboot
            cli = OtaDevice(cli_path, endpoint)
            check(cli_path, endpoint, candidate, boot_reconnect=True)
            cli('ota-upload', baseline, timeout=OTA_WRITE_TIMEOUT)
            check(cli_path, endpoint, candidate, hold_commit=True)
            ready = cli('ota-status')
            assert ready['state'] == 2 and ready['boot_slot'] == ready['running_slot'], ready
            cli('ota-abort')
            pipeline_reboot(cli, endpoint, baseline, candidate)
            check(cli_path, endpoint, candidate, mismatch=True)
            assert cli('ota-status')['pending_confirm']
            rolled_back = cli.reboot()
            assert rolled_back['elf_sha256'] == identity(baseline)[1] and not rolled_back['pending_confirm'], rolled_back


if __name__ == '__main__':
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--cli', required=True)
    ap.add_argument('--endpoint', required=True)
    ap.add_argument('--baseline', required=True)
    ap.add_argument('--candidate', required=True)
    ap.add_argument('--stack-wait', type=float, default=0, help='hold Ready for console stack observation before reboot')
    args = ap.parse_args()
    run(args.cli, args.endpoint, args.baseline, args.candidate, args.stack_wait)
