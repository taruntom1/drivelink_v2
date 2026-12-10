#!/usr/bin/env python3
"""Build and flash bench, debug or normal firmware on the bare board (never validation).

Run from any directory. Full command output goes to build/bench_fw/<mode>.log.
After bench or debug checks, always run `python tools/bench_fw.py normal` from the repo
root to restore normal firmware. Both commands default to protocol UART COM3.
"""
import argparse
import csv
from dataclasses import dataclass
import hashlib
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys
import zlib

import validate


FIRMWARE = validate.ROOT / validate.FW_S3
HIL_APP = validate.ROOT / 'firmware/test/uart_comm'
OUT = validate.ROOT / 'build' / 'bench_fw'
BENCH = ['-B', 'build_bench', '-D', 'SDKCONFIG=build_bench/sdkconfig',
         '-D', 'SDKCONFIG_DEFAULTS=sdkconfig.defaults;sdkconfig.bench']
NORMAL = ['-B', 'build', '-D', 'SDKCONFIG=sdkconfig',
          '-D', 'SDKCONFIG_DEFAULTS=sdkconfig.defaults']
XIP = ['-B', 'build_xip', '-D', 'SDKCONFIG=build_xip/sdkconfig',
       '-D', 'SDKCONFIG_DEFAULTS=sdkconfig.defaults;sdkconfig.xip']
DEBUG = ['-B', 'build_debug', '-D', 'SDKCONFIG=build_debug/sdkconfig',
         '-D', 'SDKCONFIG_DEFAULTS=sdkconfig.defaults;sdkconfig.debug']
OTA_IMAGE = ['-B', 'build_ota', '-D', 'SDKCONFIG=build_ota/sdkconfig',
             '-D', 'SDKCONFIG_DEFAULTS=sdkconfig.defaults', '-D', 'PROJECT_VER=f9-candidate']


def check_config(mode):
    folder = {'bench': 'build_bench', 'normal': 'build', 'xip': 'build_xip', 'debug': 'build_debug',
              'ota-image': 'build_ota'}[mode]
    header = FIRMWARE / folder / 'config' / 'sdkconfig.h'
    enabled = bool(re.search(r'^\s*#\s*define\s+CONFIG_CORE_BENCH_CRASH\s+1\b',
                             header.read_text(encoding='utf-8'), re.MULTILINE))
    if enabled != (mode == 'bench'):
        raise validate.Failed(f'{header}: CONFIG_CORE_BENCH_CRASH must be '
                              + ('enabled for bench' if mode == 'bench' else 'off for normal'))
    content = header.read_text(encoding='utf-8')
    for option in ('PARTITION_TABLE_CUSTOM', 'BOOTLOADER_APP_ROLLBACK_ENABLE', 'ESPTOOLPY_FLASHSIZE_16MB'):
        if not re.search(r'^\s*#\s*define\s+CONFIG_' + option + r'\s+1\b', content, re.MULTILINE):
            raise validate.Failed(f'{header}: CONFIG_{option} must be enabled')
    if not re.search(r'^\s*#\s*define\s+CONFIG_PARTITION_TABLE_CUSTOM_FILENAME\s+"partitions.csv"\s*$', content, re.MULTILINE):
        raise validate.Failed(f'{header}: expected the F9 partitions.csv')
    for option in ('SPIRAM_XIP_FROM_PSRAM', 'SPIRAM_FETCH_INSTRUCTIONS', 'SPIRAM_RODATA'):
        present = bool(re.search(r'^\s*#\s*define\s+CONFIG_' + option + r'\s+1\b', content, re.MULTILINE))
        if present != (mode == 'xip'):
            raise validate.Failed(f'{header}: CONFIG_{option} must be ' + ('on for xip' if mode == 'xip' else 'off'))
    for option, on in (('HEAP_POISONING_COMPREHENSIVE', mode == 'debug'),
                       ('FREERTOS_WATCHPOINT_END_OF_STACK', mode != 'debug')):
        if bool(re.search(r'^\s*#\s*define\s+CONFIG_' + option + r'\s+1\b', content, re.MULTILINE)) != on:
            raise validate.Failed(f'{header}: CONFIG_{option} must be ' + ('on' if on else 'off') + f' for {mode}')


@dataclass(frozen=True)
class AppImage:
    path: Path
    elf_sha: str
    version: str
    project: str


def app_image(path):
    path = Path(path)
    blob = path.read_bytes()
    # ESP32-S3 image + first segment header + esp_app_desc_t. Require
    # the appended IDF SHA-256, covering every segment and the descriptor.
    if (len(blob) < 320 or blob[0] != 0xe9 or blob[12:14] != b'\x09\0'
            or blob[23] != 1 or blob[32:36] != bytes.fromhex('3254cdab')
            or hashlib.sha256(blob[:-32]).digest() != blob[-32:]):
        raise ValueError(f'{path}: expected a complete IDF-built ESP32-S3 app image with SHA-256')
    version = blob[48:80].split(b'\0', 1)[0].decode('utf-8')
    project = blob[80:112].split(b'\0', 1)[0].decode('utf-8')
    elf_sha = blob[176:208].hex()
    if not version or not project or not int(elf_sha, 16):
        raise ValueError(f'{path}: missing IDF app identity')
    return AppImage(path, elf_sha, version, project)


def build_app(mode, logfile):
    options = {'normal': NORMAL, 'bench': BENCH,
               'hil-app': ['-B', 'build', '-D', 'SDKCONFIG=build/sdkconfig']}[mode]
    cwd = HIL_APP if mode == 'hil-app' else FIRMWARE
    env = validate.idf_env()
    idf = str(Path(env['IDF_PATH']) / 'tools' / 'idf.py')
    with logfile.open('w', encoding='utf-8') as log:
        validate.run_step('bench_fw', validate.Step(
            'build', ['python', idf, *options, 'reconfigure', 'build'],
            cwd=cwd, env=env, warning_free=True), log, verbose=False)
    if mode != 'hil-app':
        check_config(mode)
    build = cwd / options[1]
    filename = 'uart_comm_test.bin' if mode == 'hil-app' else 'drivelink_v2.bin'
    image = app_image(build / filename)
    if image.project != ('uart_comm_test' if mode == 'hil-app' else 'drivelink_v2'):
        raise ValueError(f'unexpected project {image.project} for {mode}')
    return image


def active_slot(data):
    """Resolve a known-good OTA select record; refuse pending or ambiguous boot state."""
    if len(data) != 8192:
        raise ValueError('unexpected OTA select data length')
    selected = []
    for offset in (0, 4096):
        seq, state, crc = struct.unpack_from('<I20xII', data, offset)
        if seq == 0xffffffff or crc != zlib.crc32(data[offset:offset + 4], 0xffffffff):
            continue
        if seq == 0 or state not in (0, 1, 2, 3, 4, 0xffffffff):
            raise ValueError('invalid OTA select record')
        if state not in (3, 4):
            selected.append((seq, state))
    if not selected:
        if data == b'\xff' * len(data):
            return 0
        raise ValueError('no bootable OTA select record')
    seq, state = max(selected)
    if state not in (2, 0xffffffff) or any(n == seq and s != state for n, s in selected):
        raise ValueError('OTA select record is pending or ambiguous')
    return (seq - 1) % 2


NOT_STARTED = 3  # _slot-flash exit code: refused before the port was opened


class FlashNotStarted(RuntimeError):
    """The guarded flash stopped before opening the port; the board is untouched."""


class SlotFlash:
    """Read back the production flash layout and write one confirmed app slot."""

    def __init__(self, port, device_id, table, log, *, lock=None):
        self.port, self.device_id, self.table, self.log = port, device_id, table, log
        self.lock = lock
        with (FIRMWARE / 'partitions.csv').open(encoding='utf-8') as stream:
            rows = csv.reader(line for line in stream if not line.startswith('#'))
            self.partitions = {row[0].strip(): (int(row[3], 0), int(row[4], 0)) for row in rows if row}

    def program(self, esp, slot, image, write_flash):
        # Keep the verified connection open through the write. A connector
        # swap or COM reassignment cannot redirect the write to another board.
        if esp.CHIP_NAME != 'ESP32-S3' or bytes(esp.read_mac()).hex() != self.device_id:
            raise RuntimeError(f'ROM bootloader did not identify board {self.device_id}')
        loader = esp.run_stub()
        # esptool.main() invokes esp.run_stub() unless sync_stub_detected is set;
        # mark the stub resident so it reuses this session instead of re-uploading.
        loader.sync_stub_detected = True
        expected = self.table.read_bytes()
        if not expected or not loader.read_flash(0x8000, 0x1000).startswith(expected):
            raise RuntimeError('production partition table could not be verified')
        if active_slot(loader.read_flash(*self.partitions['otadata'])) != slot:
            raise RuntimeError('bootloader OTA slot differs from the recorded active slot')
        offset, size = self.partitions[f'ota_{slot}']
        if not 0 < image.path.stat().st_size <= size:
            raise ValueError(f'{image.path} does not fit in OTA slot {slot}')
        write_flash(['--baud', '460800', 'write_flash', hex(offset), str(image.path)], esp=loader)

    def write(self, slot, image):
        from bench.lock import OWNER_ENV

        env = {**validate.idf_env(), OWNER_ENV: self.lock.info.token}
        # Resolve on the exported PATH: Windows CreateProcess would otherwise
        # pick the python.exe next to this interpreter, which lacks esptool.
        python = shutil.which('python', path=env.get('PATH'))
        if not python:
            raise RuntimeError('ESP-IDF python not found on the exported PATH')
        argv = [python, str(Path(__file__).resolve()), '_slot-flash', self.port,
                self.device_id, str(slot), str(self.table), str(image.path), str(self.lock.path)]
        with self.log.open('a', encoding='utf-8') as stream:
            stream.write(subprocess.list2cmdline(argv) + '\n')
            stream.flush()
            done = subprocess.run(argv, env=env, stdout=stream, stderr=subprocess.STDOUT, timeout=180)
        if done.returncode == NOT_STARTED:
            raise FlashNotStarted(f'app-slot flash refused before opening the port; see {self.log}')
        if done.returncode:
            raise RuntimeError(f'guarded app-slot flash failed; see {self.log}')


def slot_flash(argv):
    """IDF Python subprocess entry point for a runner-owned flash.

    Every check runs before the port is opened, and a refusal there exits with
    NOT_STARTED so recovery knows the board was not touched.
    """
    try:
        port, device_id, slot, table, image, write_flash, detect_chip = prepare_slot_flash(argv)
    except Exception as error:
        print(f'REFUSED before opening the port: {type(error).__name__}: {error}', flush=True)
        return NOT_STARTED
    esp = detect_chip(port=port)
    try:
        SlotFlash(port, device_id, table, None).program(esp, slot, image, write_flash)
    finally:
        esp._port.close()
    return 0


def require_stub_reuse(version, loader_class):
    """SlotFlash.program() reuses its stub through esptool 4.x internals.

    esptool 4.x main(esp=...) calls esp.run_stub(), which returns without a
    re-upload only when ESPLoader.sync_stub_detected is set. Another major
    version may change that, so refuse before the port opens.
    """
    if str(version).split('.', 1)[0] != '4' or not hasattr(loader_class, 'sync_stub_detected'):
        raise RuntimeError(f'esptool 4.x with ESPLoader.sync_stub_detected required for stub reuse; found {version}')


def prepare_slot_flash(argv):
    sys.path.insert(0, str(validate.ROOT / 'host' / 'test'))
    from bench import read_json
    from bench.lock import delegated_owner, recovery_path

    port, device_id, slot, table, app, lock = argv
    path = Path(lock)
    delegated_owner(path)
    import esptool
    from esptool import main as write_flash
    from esptool.cmds import detect_chip
    from esptool.loader import ESPLoader

    require_stub_reuse(esptool.__version__, ESPLoader)

    recovery = read_json(recovery_path(path))
    table, app = Path(table).resolve(), Path(app).resolve()
    slot = int(slot)
    if (recovery['device_id'] != device_id or slot != recovery['slot']
            or table.parent != Path(recovery['run']) or app.parent != table.parent
            or hashlib.sha256(table.read_bytes()).hexdigest() != recovery['partition_sha']):
        raise ValueError('app-slot flash does not match the runner recovery record')
    return port, device_id, slot, table, app_image(app), write_flash, detect_chip


def bench_lock_module():
    path = str(validate.ROOT / 'host' / 'test')
    if path not in sys.path:
        sys.path.insert(0, path)
    from bench import lock
    return lock


def check_bench_access(mode):
    """Refuse a manual flash while another process owns the bench.

    A pending runner recovery blocks every image but normal, which is the
    manual restore path; the record stays until the board is verified.
    """
    lock = bench_lock_module()
    try:
        lock.require_bench_access()
    except lock.BenchLockError:
        raise
    except RuntimeError as error:
        if mode != 'normal':
            raise
        print(f'NOTE {error}. Flashing normal firmware as part of the recovery; '
              'clear the record only after docs/bench.md "HIL runner and recovery" verifies the board.')


def main(argv=None):
    argv = list(sys.argv[1:] if argv is None else argv)
    if argv[:1] == ['_slot-flash']:
        return slot_flash(argv[1:])
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest='mode', required=True)
    for mode, help_text in [('bench', 'build isolated bench firmware and flash'),
                            ('normal', 'reconfigure, build, verify bench/XiP are off, and flash'),
                            ('xip', 'build isolated PSRAM XiP evaluation firmware and flash; restore normal afterward'),
                            ('debug', 'build isolated JTAG debug firmware and flash; restore normal afterward'),
                            ('ota-image', 'build and verify an isolated distinct OTA candidate; never flash'),
                            ('hil-app', 'build the isolated UART test app for the HIL runner')]:
        command = sub.add_parser(mode, help=help_text)
        command.add_argument('--port', default='COM3', help='flash port (default: COM3)')
        command.add_argument('--dry-run', action='store_true',
                             help='show commands and config guard without exporting IDF or flashing')
    args = parser.parse_args(argv)
    if args.mode == 'hil-app':
        if args.dry_run:
            print(f'DRY RUN in {HIL_APP}: idf.py -B build -D SDKCONFIG=build/sdkconfig reconfigure build')
            return 0
        OUT.mkdir(parents=True, exist_ok=True)
        try:
            image = build_app('hil-app', OUT / 'hil-app.log')
        except (validate.Unavailable, validate.Failed, OSError, ValueError) as exc:
            print(f'FAIL hil-app: {exc}')
            return 1
        print(f'PASS hil-app: {image.path} ({image.elf_sha})')
        return 0
    options = {'bench': BENCH, 'normal': NORMAL, 'xip': XIP, 'debug': DEBUG, 'ota-image': OTA_IMAGE}[args.mode]
    actions = ['build'] if args.mode == 'bench' else ['reconfigure', 'build']
    build = [*options, *actions]
    flash = [*options, '-p', args.port, 'flash']
    if args.dry_run:
        print(f'DRY RUN in {FIRMWARE}')
        print('idf.py ' + ' '.join(f'"{a}"' if ';' in a else a for a in build))
        print(f'Check generated sdkconfig.h: bench {args.mode == "bench"}, XiP {args.mode == "xip"}')
        if args.mode != 'ota-image':
            print('idf.py ' + ' '.join(f'"{a}"' if ';' in a else a for a in flash))
        return 0

    OUT.mkdir(parents=True, exist_ok=True)
    path = OUT / f'{args.mode}.log'
    with path.open('w', encoding='utf-8') as log:
        try:
            if args.mode != 'ota-image':
                check_bench_access(args.mode)  # before the build, so a refusal costs nothing
            env = validate.idf_env()
            idf = str(Path(env['IDF_PATH']) / 'tools' / 'idf.py')
            commands = [('build', build)] if args.mode == 'ota-image' else [('build', build), ('flash', flash)]
            for title, command in commands:
                step = validate.Step(title, ['python', idf, *command], cwd=FIRMWARE,
                                     env=env, warning_free=(title == 'build'))
                if title == 'flash':
                    check_config(args.mode)  # fail closed, before opening the port
                    log.write(f'CONFIG_CORE_BENCH_CRASH verified for {args.mode}\n')
                    lock = bench_lock_module()
                    with lock.BenchLock(lock.bench_lock_path(), command=f'bench_fw.py {args.mode}'):
                        validate.run_step('bench_fw', step, log, verbose=False)
                else:
                    validate.run_step('bench_fw', step, log, verbose=False)
            if args.mode == 'ota-image':
                check_config(args.mode)
        except (validate.Unavailable, validate.Failed, OSError, RuntimeError, ValueError,
                subprocess.SubprocessError) as error:
            log.write(f'FAIL: {error}\n')
            print(f'FAIL {args.mode}: {error}\nLog: {path}')
            return 1
    result = f'image: {FIRMWARE / "build_ota" / "drivelink_v2.bin"}' if args.mode == 'ota-image' else f'flashed {args.port}'
    print(f'PASS {args.mode}: built, config checked, {result}\nLog: {path}')
    return 0


if __name__ == '__main__':
    sys.exit(main())
