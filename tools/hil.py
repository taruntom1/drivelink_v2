#!/usr/bin/env python3
"""Run and review the DriveLink bare-board HIL suites."""
from __future__ import annotations

import argparse
from collections import Counter
from contextlib import ExitStack
import datetime
import json
import os
import re
from pathlib import Path
import shutil
import signal
import subprocess
import sys
from time import sleep

import bench_fw
import validate

ROOT = validate.ROOT
HOST_TEST = ROOT / 'host' / 'test'
HIL = HOST_TEST / 'hil'
HARDWARE_LOG = ROOT / 'plans' / 'hardware-log.md'
sys.path.insert(0, str(HOST_TEST))

from bench import (Device, Snapshot, as_endpoint, load_inventory, read_json, restore, save_recovery,
                   wait_until, write_json)
from bench.lock import (LOCK_ENV, OWNER_ENV, BenchLock, BenchLockError, bench_lock_path, read_lock,
                        recovery_path, require_recovered)
from bench.safety import checked_board, snapshot_board, verify_snapshot
from bench.uart_hil import open_ready

IMAGES = ('normal', 'bench', 'hil-app')
SUITES = {'bare': IMAGES[:1], 'bare-bench': IMAGES[:2], 'nightly': IMAGES,
          'aux-pair': (), 'fixture': ()}
SUITE_RANK = {None: 0, 'bare': 1, 'bare-bench': 2, 'nightly': 3}
# Changed paths that never select a suite: docs, native and harness unit tests
# (hil-unit and CI cover them), and unit tests of the bench scripts.
AFFECTED_IGNORED = ('*.md', 'firmware/test/native/', 'host/test/hil/tests/', 'host/test/bench/tests/',
                    'host/test/test_*.py')
# (patterns, suite, pytest -k terms or None for the full suite); the first match wins.
# A pattern ending in / is a prefix; * matches within one path segment.
AFFECTED_RULES = (
    (('host/test/hil/test_uart_comm.py', 'host/test/bench/uart_hil.py'), 'nightly', ('test_uart_comm',)),
    (('firmware/components/link/', 'firmware/platforms/esp_idf/uart_comm/',
      'firmware/test/uart_comm/', 'firmware/components/rtos_util/',
      'firmware/components/core_os/backend/freertos/',
      'firmware/platforms/esp_idf/rtos_util/', 'firmware/components/core_os/include/core_os/clock.hpp',
      'firmware/platforms/esp_idf/core_os/src/clock.cpp'), 'nightly', None),
    (('firmware/components/core/', 'firmware/components/core_os/', 'firmware/components/diag/',
      'firmware/platforms/esp_idf/core_os/',
      'firmware/platforms/esp_idf/core/', 'firmware/platforms/esp_idf/diag/',
      f'{validate.FW_S3}/main/', f'{validate.FW_S3}/CMakeLists.txt',
      f'{validate.FW_S3}/partitions.csv', f'{validate.FW_S3}/sdkconfig*', 'protocol/', 'host/test/hil/', 'host/test/bench/',
      'tools/hil.py', 'tools/bench_fw.py', 'host/test/aux_bus_bench.py'), 'bare-bench', None),
    # Smoke modules the HIL tests wrap; motor_smoke is also imported by four other smokes.
    (('host/test/motor_smoke.py',), 'bare-bench',
     ('test_motor', 'test_aux', 'test_capture', 'test_servo', 'test_testgen')),
    (('host/test/loop_affinity_smoke.py',), 'bare-bench', ('test_loop_affinity',)),
    (('host/test/servo_smoke.py',), 'bare', ('test_servo',)),
    (('host/test/hardware_smoke.py',), 'bare', ('test_hardware_smoke',)),
    (('host/test/imu_smoke.py',), 'bare', ('test_imu',)),
    (('host/test/capture_smoke.py',), 'bare', ('test_capture',)),
    (('host/test/testgen_smoke.py',), 'bare', ('test_testgen',)),
    (('host/test/time_smoke.py',), 'bare', ('test_time',)),
    (('host/test/identity_smoke.py',), 'bare', ('test_identity',)),
    (('host/test/ota_smoke.py',), 'bare', ('test_ota',)),
    (('host/test/aux_smoke.py', 'host/test/aux_hil_bench.py'), 'bare', ('test_aux',)),
    (('host/test/*.py',), 'bare', None),
    (('firmware/components/mod_motor/', 'firmware/platforms/esp_idf/motor_hal/',
      'firmware/platforms/esp_idf/rotary_encoder_hal/',
      'firmware/platforms/esp_idf/module_adapters_idf/src/motor_hw_idf.cpp', 'firmware/components/cascade/',
      'firmware/components/pid/', 'firmware/components/velocity_estimator/'), 'bare-bench',
     ('test_motor', 'test_hardware_smoke', 'test_conformance')),
    (('firmware/components/mod_servo/', 'firmware/platforms/esp_idf/servo_hal/',
      'firmware/platforms/esp_idf/module_adapters_idf/src/servo_hw_idf.cpp'), 'bare',
     ('test_servo', 'test_hardware_smoke', 'test_conformance')),
    (('firmware/components/mod_imu_bno055/',
      'firmware/platforms/esp_idf/module_adapters_idf/src/bus_idf.cpp'), 'bare',
     ('test_imu', 'test_hardware_smoke', 'test_conformance')),
    (('firmware/components/mod_bus/', 'firmware/components/bus_master/',
      'firmware/platforms/esp_idf/bus_master_idf/'), 'bare',
     ('test_aux', 'test_imu', 'test_hardware_smoke', 'test_conformance')),
    (('firmware/components/mod_aux_link/',
      'firmware/platforms/esp_idf/module_adapters_idf/src/reset_line_idf.cpp', 'aux_controller/'), 'bare',
     ('test_aux', 'test_hardware_smoke', 'test_conformance')),
    (('firmware/components/mod_mock/',), 'bare',
     ('test_core', 'test_capture', 'test_testgen', 'test_motor_mock', 'test_imu_mock', 'test_conformance')),
    (('host/cli/', 'host/libdrivelink/', 'firmware/'), 'bare', None),
)
AFFECTED_NOTES = (
    (('firmware/components/mod_bus/', 'firmware/components/mod_aux_link/',
      'firmware/components/bus_master/', 'firmware/platforms/esp_idf/bus_master_idf/',
      'firmware/platforms/esp_idf/module_adapters_idf/src/reset_line_idf.cpp', 'aux_controller/'),
     'aux cases need the aux-pair suite (Phase E); deferred on a bare bench'),
)
EXIT = {'pass': 0, 'pass-after-rerun': 0, 'fail': 1, 'pending': 2, 'deferred': 2, 'error': 3}
PYTEST = [sys.executable, '-m', 'pytest', '-c', str(HIL / 'pytest.ini'), '-p', 'no:cacheprovider']


def timestamp():
    return datetime.datetime.now(datetime.timezone.utc)


def output(argv):
    return subprocess.check_output(argv, cwd=ROOT, encoding='utf-8', timeout=15).strip()


def _decode_nul_paths(raw):
    text = raw.decode('utf-8', 'replace') if isinstance(raw, (bytes, bytearray)) else raw
    return [item for item in text.split('\0') if item]


def changed_files(base, *, worktree=False):
    """Return sorted POSIX repo-relative paths changed since `base...HEAD` (plus working tree when requested)."""
    # --no-renames lists both sides of a rename, so a moved file counts where it was too.
    paths = set(_decode_nul_paths(validate.git('diff', '--name-only', '--no-renames', '-z', f'{base}...HEAD')))
    if worktree:
        paths.update(_decode_nul_paths(validate.git('diff', '--name-only', '--no-renames', '-z', '--cached')))
        paths.update(_decode_nul_paths(validate.git('diff', '--name-only', '--no-renames', '-z')))
        paths.update(_decode_nul_paths(validate.git('ls-files', '-z', '--others', '--exclude-standard')))
    return sorted(paths)


def _match_pattern(path, pattern):
    if pattern.endswith('/'):
        return path.startswith(pattern)
    if pattern.startswith('*.'):
        return path.endswith(pattern[1:])
    if '*' in pattern:
        return re.fullmatch('[^/]*'.join(map(re.escape, pattern.split('*'))), path) is not None
    return path == pattern


def select_affected(base, *, worktree=False, files=None):
    """Map changed repo paths to the minimum HIL suite and pytest `-k` expression.

    A failing git diff raises RuntimeError: guessing a suite could hide a needed run.
    """
    try:
        paths = sorted(set(files)) if files is not None else changed_files(base, worktree=worktree)
    except (OSError, subprocess.CalledProcessError) as exc:
        detail = getattr(exc, 'stderr', b'') or b''
        if isinstance(detail, (bytes, bytearray)):
            detail = detail.decode('utf-8', 'replace')
        detail = detail.strip() or str(exc)
        raise RuntimeError(f'git diff failed: {detail}; pass --suite instead') from exc

    suite = None
    full_suite = False
    terms = []
    matched = []
    notes = []
    for path in paths:
        if any(_match_pattern(path, pat) for pat in AFFECTED_IGNORED):
            continue
        rule_hit = next(((rule_suite, rule_terms) for patterns, rule_suite, rule_terms in AFFECTED_RULES
                         if any(_match_pattern(path, pat) for pat in patterns)), None)
        if rule_hit is None:
            continue
        matched.append(path)
        rule_suite, rule_terms = rule_hit
        if SUITE_RANK[rule_suite] > SUITE_RANK[suite]:
            suite = rule_suite
        if rule_terms is None:
            full_suite = True
        else:
            terms.extend(rule_terms)
        for patterns, note in AFFECTED_NOTES:
            if note not in notes and any(_match_pattern(path, pat) for pat in patterns):
                notes.append(note)

    selection = {'base': base, 'worktree': bool(worktree), 'suite': suite, 'only': None,
                 'files': paths, 'matched': matched, 'notes': notes}
    if suite is None:
        return {**selection, 'reason': 'no HIL-affected paths changed'}
    only = None if full_suite else ' or '.join(dict.fromkeys(terms))
    scope = f'{suite}' + (f' (-k {only!r})' if only else ' (full suite)')
    return {**selection, 'only': only, 'reason': f'{len(matched)} affected file(s) since {base} -> {scope}'}


def runs_root(lock_path=None):
    """Run folders sit beside the shared lock, so they outlive a worktree."""
    return bench_lock_path(lock_path).parent


def begin_report(suite, runs):
    now = timestamp()
    head = output(['git', 'rev-parse', 'HEAD'])
    git = {'sha': head, 'branch': output(['git', 'rev-parse', '--abbrev-ref', 'HEAD']),
           'dirty': bool(output(['git', 'status', '--porcelain']))}
    runs.mkdir(parents=True, exist_ok=True)
    while True:
        run_id = f'{timestamp():%Y%m%d-%H%M%S}-{head[:7]}'
        directory = runs / run_id
        try:
            directory.mkdir()
            break
        except FileExistsError:
            sleep(.1)
    return directory, {'schema': 1, 'run': {'id': run_id, 'git': git, 'suite': suite,
                                           'started': now.isoformat(), 'ended': None},
                       'bench': {}, 'boards': {}, 'tests': [], 'stacks': {}, 'artifacts': [],
                       'restore': {'attempted': False}, 'errors': [], 'verdict': 'pending'}


def invoke(argv, logfile, *, timeout, env=None):
    with logfile.open('w', encoding='utf-8') as stream:
        stream.write(subprocess.list2cmdline(argv) + '\n')
        stream.flush()
        process = subprocess.Popen(argv, cwd=ROOT, stdout=stream, stderr=subprocess.STDOUT,
                                   env=env, start_new_session=os.name != 'nt')
        try:
            return process.wait(timeout)
        except (KeyboardInterrupt, subprocess.TimeoutExpired):
            if os.name != 'nt' and process.poll() is None:
                os.killpg(process.pid, signal.SIGINT)
            try:
                process.wait(20)
            except subprocess.TimeoutExpired:
                if os.name == 'nt':
                    subprocess.run(['taskkill', '/F', '/T', '/PID', str(process.pid)],
                                   stdout=stream, stderr=subprocess.STDOUT, timeout=15)
                else:
                    os.killpg(process.pid, signal.SIGKILL)
                process.wait(10)
            raise


def collect(directory, expression):
    path = directory / 'collection.json'
    argv = [*PYTEST, str(HIL), '--ignore=' + str(HIL / 'tests'), '--collect-only',
            '--hil-collect', str(path)]
    if expression:
        argv += ['-k', expression]
    code = invoke(argv, directory / 'collect.log', timeout=60)
    if code not in (0, 5):
        raise RuntimeError(f'pytest collection exited {code}; see collect.log')
    return read_json(path)


def selected(case, suite):
    if 'bench' not in case['targets']:
        return False
    needs = set(case['needs'])
    if suite in ('aux-pair', 'fixture'):
        return suite in needs
    return (case['image'] in SUITES[suite]
            and (suite == 'nightly' or needs <= {'bare', 'console'}))


def case_deferrals(case, inventory, ports, args):
    needs, drives, pool = case['needs'], case['drives'], case['pool']
    reasons = []
    if set(needs) & {'aux-pair', 'fixture', 'motor', 'servo', 'imu'} or case['image'] not in IMAGES:
        reasons.append('equipment workflow outside the A3 main-board suite')
    missing = inventory.missing_tags(needs)
    if missing:
        reasons.append('missing equipment: ' + ', '.join(missing))
    if not ports['main']:
        reasons.append('main protocol port unavailable')
    if 'console' in needs and not ports['console']:
        reasons.append('main console port unavailable')
    if drives or pool:
        reasons.extend(inventory.unattended_pin_reasons(drives))
    if pool and len(inventory.pool_pins(pool[1])) < pool[0]:
        reasons.append(f'needs {pool[0]} eligible unconnected GPIOs for pool check')
    if case['nodeid'].startswith('test_ota.py::') and not args.ota_baseline:
        reasons.append('requires explicit IDF-built OTA baseline and candidate binaries')
    return reasons


def available_ports(inventory):
    from serial.tools.list_ports import comports

    present = {port.device.casefold() for port in comports()}

    def resolve(spec):
        if not spec:
            return None
        try:
            port = spec.resolve()
        except RuntimeError:
            return None
        return port if port.casefold() in present else None

    return {'main': resolve(inventory.main.protocol), 'console': resolve(inventory.main.console),
            'aux_console': resolve(inventory.aux.console) if inventory.aux else None}


def cli_defaults(args):
    suffix = '.exe' if os.name == 'nt' else ''
    preset = 'windows-mingw' if os.name == 'nt' else 'linux'
    build = ROOT / 'host' / 'superbuild' / 'build' / preset
    cli = args.cli or build / 'cli' / f'drivelink-cli{suffix}'
    if not cli.is_file():
        raise ValueError(f'host CLI missing: {cli}; build the host or supply --cli')
    probes = {}
    for name in ('async', 'link'):
        option = getattr(args, f'probe_{name}', None)
        path = option or build / 'test' / f'{name}_probe{suffix}'
        if option and not path.is_file():
            raise ValueError(f'probe missing: {path}')
        if path.is_file():
            probes[name] = path.resolve()
    return cli.resolve(), probes


def host_env():
    env = dict(os.environ)
    if os.name == 'nt':
        env['PATH'] = os.pathsep.join([*map(str, validate.QT_DIRS), env['PATH']])
    return env


def stack_reference(path):
    reference = read_json(path)
    if (not isinstance(reference, dict) or set(reference) != {'normal', 'bench'}
            or any(not isinstance(tasks, dict) or any(not name or type(value) is not int or value <= 1024
                       for name, value in tasks.items()) for tasks in reference.values())):
        raise ValueError('stack baseline requires normal/bench maps of task names to free bytes above 1024')
    return reference


def attempt_result(directory, batch, row, session, deferred):
    node = row['id']
    phases = session['results'].get(node, [])
    outcomes = {phase['phase']: phase['outcome'] for phase in phases}
    if node in deferred:
        verdict = 'deferred'
    elif node in session['guard_errors'] or outcomes.get('setup') == 'failed' or outcomes.get('teardown') == 'failed':
        verdict = 'error'
    elif outcomes.get('call') == 'failed':
        verdict = 'fail'
    elif outcomes == {'setup': 'passed', 'call': 'passed', 'teardown': 'passed'}:
        verdict = 'pass'
    else:
        verdict = 'error'
    metrics = {}
    files = [(batch / name).relative_to(directory).as_posix()
             for name in ('junit.xml', 'pytest.log', 'cli.jsonl') if (batch / name).is_file()]
    for record in batch.glob('*/evidence.json'):
        evidence = read_json(record)
        if evidence['nodeid'] != node:
            continue
        metrics.update(evidence['metrics'])
        files.append(record.relative_to(directory).as_posix())
        for name in evidence['files']:
            path = (record.parent / name).resolve()
            if path.is_relative_to(directory.resolve()) and path.is_file():
                files.append(path.relative_to(directory).as_posix())
            elif verdict == 'pass':
                verdict = 'error'
    return {'verdict': verdict, 'duration_s': sum(p['duration_s'] for p in phases),
            'phases': phases, 'reasons': deferred.get(node, []), 'metrics': metrics,
            'evidence': files, 'batch': batch.name}


class GuardedFlash:
    """A SlotFlash whose writes are recorded in the shared recovery record first.

    `mutated` turns true before any write or pytest batch can change the board,
    and goes back only when the flash child refused before opening the port.
    """

    def __init__(self, flash, guard, record):
        self.flash, self.guard, self.record = flash, guard, record

    @property
    def port(self):
        return self.flash.port

    def mark(self, value):
        if self.record.get('mutated') is not value:
            self.record['mutated'] = value
            write_json(self.guard, self.record)

    def write(self, slot, image):
        before = self.record.get('mutated', True)
        self.mark(True)
        try:
            self.flash.write(slot, image)
        except bench_fw.FlashNotStarted:
            self.mark(before)
            raise


def board_unchanged(device, snapshot, slot, original_sha):
    """Verify the board still runs its preflight app, slot and saved layout."""
    _, _, ota = checked_board(device, snapshot.device_id)
    if ota['running_slot'] != slot or ota['elf_sha256'] != original_sha:
        raise RuntimeError('board firmware or active slot differs from preflight')
    verify_snapshot(device, snapshot)


class Run:
    def __init__(self, args, directory, report):
        self.args, self.directory, self.report = args, directory, report
        self.device = self.lock = self.snapshot = self.flash = None
        self.images = {}
        self.active = None
        self.slot = None
        self.guard = None

    def note(self, message):
        print(message, flush=True)
        with (self.directory / 'runner.log').open('a', encoding='utf-8') as stream:
            stream.write(f'{timestamp().isoformat()} {message}\n')

    def error(self, exc):
        self.report['errors'].append(str(exc))
        self.note(f'ERROR {exc}')

    def execute(self, lock):
        self.lock = lock
        require_recovered(lock.path)
        args = self.args
        inventory = load_inventory(args.inventory)
        self.report['bench'] = dict(name=inventory.name, inventory_sha=inventory.sha256,
                                    harness=inventory.harness.revision, tags=inventory.equipment.tags)
        owner = lock.info.to_dict()
        owner.pop('token')
        stale = lock.stale_takeover
        if stale is not None:
            previous = stale['previous'].copy()
            previous.pop('token')
            stale = dict(stale, previous=previous)
        self.report['bench'].update(lock=owner, stale_takeover=stale)
        reasons = inventory.unattended_pin_reasons(())
        if reasons:
            raise RuntimeError('; '.join(reasons))
        if getattr(args, 'build_host', False):
            self.note('Validating Windows host tools')
            result = invoke([sys.executable, str(ROOT / 'tools' / 'validate.py'),
                             '--only', 'host-win', '--force'],
                            self.directory / 'host-validation.log', timeout=5400)
            if result:
                raise RuntimeError(f'host-win validation failed (exit {result}); see host-validation.log')
        cases = [case for case in collect(self.directory, args.only) if selected(case, args.suite)]
        ports = available_ports(inventory)
        self.report['boards']['main'] = dict(device_id=inventory.main.device_id, port=ports['main'],
                                            console=ports['console'], images=[])
        rows = self.report['tests']
        for case in cases:
            missing = case_deferrals(case, inventory, ports, args)
            rows.append(dict(id=case['nodeid'], image=case['image'], checklist=case['checklist'],
                             verdict='deferred' if missing else 'pending', reasons=missing,
                             attempts=[], metrics={}, evidence=[], duration_s=0, rerun=False))
        if not rows:
            self.report['run']['note'] = (f'{args.suite}: automation deferred until qualified cases exist'
                                          if not SUITES[args.suite] else f'no collected cases for suite {args.suite}')
        if not any(row['verdict'] == 'pending' for row in rows):
            return
        self.cli, self.probes = cli_defaults(args)
        self.inventory = inventory
        self.device = Device(self.cli, as_endpoint(ports['main']),
                             transcript=self.directory / 'runner-cli.jsonl', env=host_env())
        info, instances, ota = checked_board(self.device, inventory.main.device_id)
        self.active, self.slot = ota['elf_sha256'], ota['running_slot']
        self.snapshot = snapshot_board(self.device, info, instances)
        stack_reference(args.stack_baseline)
        self.stack_file = self.directory / 'stack_baseline.json'
        shutil.copyfile(args.stack_baseline, self.stack_file)

        for mode in IMAGES:
            if mode == 'normal' or any(row['image'] == mode and row['verdict'] == 'pending' for row in rows):
                self.note(f'Building {mode}')
                built = bench_fw.build_app(mode, self.directory / f'build-{mode}.log')
                copy = self.directory / f'{mode}.bin'
                shutil.copyfile(built.path, copy)
                self.images[mode] = bench_fw.app_image(copy)
        if args.ota_baseline:
            self.check_ota_images()
        table = self.directory / 'partition-table.bin'
        shutil.copyfile(bench_fw.FIRMWARE / 'build' / 'partition_table' / 'partition-table.bin', table)
        snapshot_file = self.directory / 'snapshot.json'
        save_recovery(snapshot_file, self.snapshot)
        flash = bench_fw.SlotFlash(ports['main'], inventory.main.device_id, table,
                                   self.directory / 'flash.log', lock=lock)
        _, _, current = checked_board(self.device, inventory.main.device_id)
        if (current['running_slot'], current['elf_sha256']) != (self.slot, self.active):
            raise RuntimeError('board firmware or active slot changed during the builds')
        verify_snapshot(self.device, self.snapshot)
        self.guard = recovery_path(lock.path)
        self.recovery = dict(run=str(self.directory.resolve()), inventory=str(inventory.path),
                             inventory_sha=inventory.sha256, device_id=inventory.main.device_id,
                             cli=str(self.cli), slot=self.slot, normal_sha=self.images['normal'].elf_sha,
                             original_sha=self.active, mutated=False, partition_sha=file_sha(table),
                             command=subprocess.list2cmdline([sys.executable, str(Path(__file__).resolve()),
                                       'recover', self.directory.name, '--lock-path', str(lock.path)]))
        write_json(self.guard, self.recovery)
        self.flash = GuardedFlash(flash, self.guard, self.recovery)
        try:
            for mode in IMAGES:
                group = [row for row in rows if row['image'] == mode and row['verdict'] == 'pending']
                if group:
                    self.switch(mode)
                    self.run_group(mode, group, f'{mode}-initial')
                    for index, row in enumerate(group, 1):
                        if row['verdict'] == 'fail':
                            self.verify(mode)
                            self.run_group(mode, [row], f'{mode}-rerun-{index}')
        finally:
            self.restore()

    def check_ota_images(self):
        a, b = (bench_fw.app_image(path) for path in (self.args.ota_baseline, self.args.ota_candidate))
        if (a.project != 'drivelink_v2' or b.project != a.project
                or a.elf_sha != self.images['normal'].elf_sha or a.elf_sha == b.elf_sha
                or a.version == b.version):
            raise ValueError('OTA requires the built normal baseline and a distinct production candidate')

    def switch(self, mode):
        image = self.images[mode]
        flashed = image.elf_sha != self.active
        self.note(f'{mode}: {"flashing confirmed app slot" if flashed else "ELF already matches"}')
        if flashed:
            # A failed flash leaves the active app unknown until it is read back.
            self.active = None
            self.flash.write(self.slot, image)
        self.verify(mode)
        self.active = image.elf_sha
        self.report['boards']['main']['images'].append(
            dict(mode=mode, elf_sha=image.elf_sha, version=image.version, flashed=flashed, slot=self.slot))

    def verify(self, mode):
        if mode == 'hil-app':
            serial_port, _ = open_ready(self.flash.port)
            serial_port.close()
        else:
            _, _, ota = checked_board(self.device, self.inventory.main.device_id)
            if ota['running_slot'] != self.slot or ota['elf_sha256'] != self.images[mode].elf_sha:
                raise RuntimeError(f'{mode}: unexpected active firmware or OTA slot')
            verify_snapshot(self.device, self.snapshot)

    def run_group(self, mode, rows, name):
        batch = self.directory / name
        batch.mkdir()
        argv = [*PYTEST, '-s', '--target', 'bench', '--image', mode, '--inventory', str(self.inventory.path),
                '--inventory-sha', self.inventory.sha256, '--run-snapshot', str(self.directory / 'snapshot.json'),
                '--image-sha', self.images[mode].elf_sha, '--image-slot', str(self.slot),
                '--lock-held', '--lock-path', str(self.lock.path), '--cli', str(self.cli),
                '--evidence', str(batch), '--junitxml', str(batch / 'junit.xml')]
        for probe, path in self.probes.items():
            argv += [f'--probe-{probe}', str(path)]
        if self.args.ota_baseline:
            argv += ['--ota-baseline', str(self.args.ota_baseline.resolve()),
                     '--ota-candidate', str(self.args.ota_candidate.resolve())]
        argv += [str(HIL / row['id']) for row in rows]
        self.note(f'{name}: {len(rows)} selected')
        self.flash.mark(True)  # tests change the layout and may reboot the board
        env = {**host_env(), OWNER_ENV: self.lock.info.token, LOCK_ENV: str(self.lock.path),
               'DRIVELINK_HIL_CLI_LOG': str(batch / 'cli.jsonl'),
               'DRIVELINK_HIL_LAYOUT_RECOVERY': str(batch / 'layout-recovery.json'),
               'DRIVELINK_HIL_STACK_BASELINE': str(self.stack_file)}
        code = invoke(argv, batch / 'pytest.log', timeout=1800, env=env)
        if not (batch / 'session.json').is_file() or not (batch / 'junit.xml').is_file():
            raise RuntimeError(f'{name}: pytest infrastructure failed (exit {code}); see {batch}')
        session = read_json(batch / 'session.json')
        deferred = {item['nodeid']: item['reasons'] for item in read_json(batch / 'deferred.json')['deferred']}
        for row in rows:
            if row['id'] not in session['results'] and row['id'] not in deferred:
                continue
            attempt = attempt_result(self.directory, batch, row, session, deferred)
            row['attempts'].append(attempt)
            row['rerun'] = len(row['attempts']) == 2
            outcome = attempt['verdict']
            row['verdict'] = 'pass-after-rerun' if outcome == 'pass' and row['rerun'] else outcome
            if row['rerun'] and outcome == 'deferred':
                row['verdict'] = 'fail'
            row['reasons'].extend(attempt['reasons'])
            row['duration_s'] += attempt['duration_s']
            row['metrics'] = attempt['metrics']
            row['evidence'].extend(attempt['evidence'])
            if 'stacks' in attempt['metrics']:
                minimum = self.report['stacks'].setdefault('main', {}).setdefault(mode, {})
                for task, free in attempt['metrics']['stacks'].items():
                    minimum[task] = min(minimum.get(task, free), free)
        if code not in (0, 1) or session['guard_errors'] or any(row['verdict'] in ('pending', 'error') for row in rows):
            raise RuntimeError(f'{name}: setup, cleanup or evidence failed; see {batch}')

    def restore(self):
        self.note('Restoring normal firmware and verifying the saved board state')
        restore = self.report['restore']
        restore.update(attempted=True, image='normal', image_verified=False, layout_verified=False,
                       disarmed=False, bench_refused=False)
        try:
            restore_board(self.device, self.flash, self.slot, self.images['normal'], self.snapshot, restore,
                          recovery_root=self.directory)
        except Exception as exc:
            self.error(exc)
            if not self.recovery.get('mutated', True) and self.unchanged():
                return
            self.retain()
        except BaseException:
            self.error('restore interrupted')
            self.retain()
            raise
        else:
            self.guard.unlink()

    def unchanged(self):
        """Clear the record when nothing changed the board and it still matches preflight."""
        try:
            board_unchanged(self.device, self.snapshot, self.slot, self.recovery['original_sha'])
        except Exception as exc:
            self.error(f'unchanged-board check failed: {exc}')
            return False
        self.report['restore']['unchanged_verified'] = True
        self.guard.unlink()
        self.note('No write or test changed the board; it still matches preflight. Recovery record cleared.')
        return True

    def retain(self):
        restore = self.report['restore']
        restore['recovery'] = self.recovery['command']
        self.note(f"Recovery record retained at {self.guard}. Run {restore['recovery']}")


def repair_test_layout(device, recovery_root, device_id):
    if recovery_root is None:
        return False
    records = sorted([*recovery_root.glob('*/layout-recovery.json'),
                      *recovery_root.glob('*/*/aux_recovery.json')])
    if not records:
        return False
    if len(records) != 1:
        raise RuntimeError('multiple test layout recovery records remain; reconcile them before recovery')
    saved = Snapshot.from_json(read_json(records[0]))
    if saved.device_id != device_id:
        raise RuntimeError(f'test recovery record has the wrong device ID: {records[0]}')
    restore(device, saved, allow_safe_mode=True, abort_capture=True)
    records[0].rename(records[0].with_suffix('.restored.json'))
    return True


def restore_board(device, flash, slot, normal, snapshot, result, *, recovery_root=None):
    try:
        info = device.connect(timeout=6)
    except AssertionError:
        info = None
    if info and info['device_id'].lower() != snapshot.device_id.lower():
        raise RuntimeError('wrong board during restore')
    ota = device('ota-status') if info else None
    if ota and (ota['running_slot'] != slot or ota['boot_slot'] != slot
                or ota['state'] != 0 or ota['pending_confirm']):
        raise RuntimeError('OTA state or active slot changed; inspect it before recovery')
    if not ota or ota['elf_sha256'] != normal.elf_sha:
        if info and device('status')['arm_state'] != 0:
            # DISARM is always accepted. A latched fault (2) is disarmed, and
            # the reboot after the flash clears the latch.
            try:
                device('disarm')
                wait_until(lambda: device('status')['arm_state'] in (0, 2), 'disarmed or faulted state', timeout=3)
            except AssertionError:
                if (not repair_test_layout(device, recovery_root, snapshot.device_id)
                        or device('status')['arm_state'] not in (0, 2)):
                    raise RuntimeError('device is not disarmed; resolve its state before flashing') from None
        flash.write(slot, normal)
    info = device.connect()
    ota = device('ota-status')
    if (info['device_id'].lower() != snapshot.device_id or ota['elf_sha256'] != normal.elf_sha
            or ota['running_slot'] != slot or ota['boot_slot'] != slot or ota['pending_confirm']
            or ota['state'] != 0):
        raise RuntimeError('normal app identity could not be verified')
    result['image_verified'] = True
    repair_test_layout(device, recovery_root, snapshot.device_id)
    checked_board(device, snapshot.device_id)
    result['disarmed'] = True
    verify_snapshot(device, snapshot)
    result['layout_verified'] = True
    refusal = device('bench-crash', code=5)
    if (refusal.get('result'), refusal.get('detail')) != (1, 9):
        raise RuntimeError(f'normal firmware did not explicitly refuse bench-crash: {refusal}')
    result['bench_refused'] = True


def overall(report):
    values = {row['verdict'] for row in report['tests']}
    if report['errors'] or 'error' in values:
        return 'error'
    if 'fail' in values:
        return 'fail'
    if 'pass-after-rerun' in values:
        return 'pass-after-rerun'
    if 'pass' in values:
        return 'pass'
    return 'pending' if 'pending' in values else 'deferred'


def summary(report):
    counts = Counter(row['verdict'] for row in report['tests'])
    reruns = sum(1 for row in report['tests'] if row.get('rerun'))
    text = ', '.join(f'{number} {name}' for name, number in sorted(counts.items())) or 'no cases'
    return text + (f'; {reruns} rerun' + ('s' if reruns != 1 else '') if reruns else '')


def run(args):
    affected_base = getattr(args, 'affected', None)
    selection = None
    ci_result = getattr(args, 'ci_result', None)
    if affected_base is not None:
        selection = select_affected(affected_base, worktree=getattr(args, 'worktree', False))
        for note in selection['notes']:
            print(f'NOTE {note}', flush=True)
        if selection['suite'] is None:
            # Nothing to run: no run folder, no report, no hardware-log row.
            print(f"nothing to run: {selection['reason']}", flush=True)
            if ci_result:
                write_json(ci_result, {'status': 'empty'})
            return 0
        args.suite = selection['suite']
        args.only = selection['only']
    elif not getattr(args, 'suite', None):
        args.suite = 'bare'
    lock = BenchLock(bench_lock_path(args.lock_path))
    with ExitStack() as stack:
        try:
            stack.enter_context(lock)
        except (BenchLockError, OSError) as exc:
            if ci_result and isinstance(exc, BenchLockError) and exc.owner is not None:
                write_json(ci_result, {'status': 'busy'})
                print('Skipped: bench busy', flush=True)
                return 0
            return run_with_report(args, selection, lock, lock_error=exc)
        return run_with_report(args, selection, lock)


def run_with_report(args, selection, lock, *, lock_error=None):
    directory, report = begin_report(args.suite, lock.path.parent)
    if selection is not None:
        report['run']['affected'] = selection
    runner = Run(args, directory, report)
    write_json(directory / 'report.json', report)
    try:
        if lock_error is not None:
            raise lock_error
        runner.execute(lock)
    except (Exception, KeyboardInterrupt) as exc:
        runner.error('interrupted' if isinstance(exc, KeyboardInterrupt) else exc)
    finally:
        report['run']['ended'] = timestamp().isoformat()
        report['verdict'] = overall(report)
        report['artifacts'] = sorted(path.relative_to(directory).as_posix()
                                     for path in directory.rglob('*') if path.is_file()
                                     and path.name != 'report.json')
        write_json(directory / 'report.json', report)
        print(f"{report['verdict']} ({summary(report)}): {directory / 'report.json'}")
    if ci_result := getattr(args, 'ci_result', None):
        write_json(ci_result, {'status': 'reported', 'report_dir': str(directory),
                               'verdict': report['verdict']})
    return EXIT[report['verdict']]


def file_sha(path):
    import hashlib

    return hashlib.sha256(path.read_bytes()).hexdigest()


def run_directory(arg, lock_path=None):
    path = Path(arg)
    if not path.is_absolute() and len(path.parts) == 1:
        path = runs_root(lock_path) / path
    return path.resolve()


def recover(args):
    directory = run_directory(args.run, args.lock_path)
    with BenchLock(bench_lock_path(args.lock_path)) as lock:
        guard = recovery_path(lock.path)
        record = read_json(guard)
        if Path(record['run']).resolve() != directory:
            raise ValueError(f'{directory} does not own the recovery record at {guard}')
        inventory = load_inventory(record['inventory'])
        if inventory.sha256 != record['inventory_sha'] or inventory.unattended_pin_reasons(()):
            raise ValueError('recovery requires the unchanged, unloaded inventory')
        port = inventory.main.protocol.resolve()
        cli = Device(record['cli'], as_endpoint(port), transcript=directory / 'recovery-cli.jsonl', env=host_env())
        snapshot = Snapshot.from_json(read_json(directory / 'snapshot.json'))
        normal = bench_fw.app_image(directory / 'normal.bin')
        table = directory / 'partition-table.bin'
        if (file_sha(table) != record['partition_sha'] or normal.elf_sha != record['normal_sha']
                or snapshot.device_id != record['device_id'] or snapshot.device_id != inventory.main.device_id):
            raise ValueError('recovery artifacts do not match the saved board or firmware')
        flash = GuardedFlash(bench_fw.SlotFlash(port, inventory.main.device_id, table,
                                                directory / 'recovery-flash.log', lock=lock), guard, record)
        restore = {}
        try:
            restore_board(cli, flash, record['slot'], normal, snapshot, restore, recovery_root=directory)
            message = 'Verified normal image, saved layout, disarm, and bench command refusal.'
        except Exception as exc:
            # Records from before the flag existed count as changed.
            if record.get('mutated', True) or 'original_sha' not in record:
                raise
            board_unchanged(cli, snapshot, record['slot'], record['original_sha'])
            restore.update(unchanged_verified=True, restore_error=str(exc))
            message = ('Normal firmware was not restored, but no write or test changed the board and it '
                       'still matches preflight.')
        write_json(directory / 'recovery-result.json', restore)
        guard.unlink()
    print(message)
    return 0


def read_report(directory):
    report = read_json(directory / 'report.json')
    if (report['schema'] != 1 or report['verdict'] not in EXIT or report['verdict'] != overall(report)
            or report['run']['id'] != directory.name or not report['run']['ended']):
        raise ValueError('invalid run report schema, identity, or verdict')
    for name in set(report['artifacts']).union(*(row['evidence'] for row in report['tests'])):
        path = (directory / name).resolve()
        if not path.is_relative_to(directory) or not path.is_file():
            raise ValueError(f'invalid evidence path: {name}')
    restore = report['restore']
    if report['verdict'] in ('pass', 'pass-after-rerun') and (
            not all(restore.get(key) is True for key in ('attempted', 'image_verified', 'layout_verified',
                                                        'disarmed', 'bench_refused'))
            or restore.get('image') != 'normal'):
        raise ValueError('passing report lacks verified normal restoration')
    return report


def review(args):
    directory = run_directory(args.run, args.lock_path)
    report = read_report(directory)
    print(f"Evidence verified for {report['run']['id']} ({report['verdict']})")
    return EXIT[report['verdict']]


def draft_log(report, directory, note=''):
    run, board = report['run'], report['boards'].get('main', {})
    counts = Counter(row['verdict'] for row in report['tests'])
    imgs = ', '.join(f"{row['mode']} {row['elf_sha'][:16]}" for row in board.get('images', []))
    steps = ', '.join(f'{number} {name}' for name, number in sorted(counts.items()))
    lowest = [free for tasks in report['stacks'].get('main', {}).values() for free in tasks.values()]
    result = f"{report['verdict']} ({steps or 'no cases'})."
    reruns = sum(1 for row in report['tests'] if row.get('rerun'))
    if reruns:
        result += f" {reruns} test{'s' if reruns != 1 else ''} needed a rerun."
    if lowest:
        result += f' Minimum free stack {min(lowest)} B.'
    if report['restore'].get('bench_refused'):
        result += ' Normal image and layout restored.'
    elif report['restore'].get('unchanged_verified'):
        result += ' Board unchanged since preflight; normal image not restored.'
    elif report['restore']['attempted']:
        result += ' Restore unverified.'
    else:
        result += ' No restore attempted.'
    if note:
        result += ' ' + note
    base = directory.parent
    # The default run folder is build/hil in the primary checkout.
    evidence = (directory.relative_to(base.parents[1]).as_posix()
                if base.name == 'hil' and base.parent.name == 'build' else directory.as_posix())
    fields = [run['started'][:10], f"HIL {run['suite']}",
              f"{run['id']}, {run['git']['sha'][:7]}, {board.get('device_id', '—')} on {board.get('port') or '—'}"
              + (f', {imgs}' if imgs else ''), f'{result} Evidence: {evidence}/report.json']
    return '| ' + ' | '.join(field.replace('|', r'\|').replace('\n', ' ') for field in fields) + ' |'


def log(args):
    directory = run_directory(args.run, args.lock_path)
    report = read_report(directory)
    row = draft_log(report, directory, args.note)
    if args.write:
        original = HARDWARE_LOG.read_text(encoding='utf-8')
        if report['run']['id'] not in original:
            lines = original.splitlines(keepends=True)
            divider = next(i for i, line in enumerate(lines) if line.startswith('|---'))
            lines.insert(divider + 1, row + '\n')
            HARDWARE_LOG.write_text(''.join(lines), encoding='utf-8')
    print(row)
    return 0


def status(args):
    lock = BenchLock(bench_lock_path(args.lock_path))
    latest = sorted(lock.path.parent.glob('*/report.json'))
    state = {'latest': str(latest[-1]) if latest else None}
    owner = read_lock(lock.path)
    state['lock'] = owner.to_dict() if owner else None
    state['recovery_pending'] = recovery_path(lock.path).exists()
    try:
        inventory = load_inventory(args.inventory)
    except FileNotFoundError:
        state['inventory'] = f'missing: {args.inventory}'
        print(json.dumps(state, indent=2))
        return 2
    ports = available_ports(inventory)
    state.update(bench=inventory.name, inventory_sha=inventory.sha256, ports=ports)
    try:
        with lock:
            require_recovered(lock.path)
            if ports['main']:
                cli, _ = cli_defaults(args)
                info = Device(cli, as_endpoint(ports['main']), env=host_env()).connect()
                if info['device_id'].lower() != inventory.main.device_id:
                    raise RuntimeError(f"unexpected board: {info['device_id']}")
                state['main'] = info
    except BenchLockError as exc:
        state['lock'] = exc.owner.to_dict() if exc.owner else str(exc)
    except (ValueError, RuntimeError, AssertionError) as exc:
        state['probe'] = str(exc)
    print(json.dumps(state, indent=2))
    return 0


def affected_cmd(args):
    selection = select_affected(args.base, worktree=args.worktree)
    if args.json:
        print(json.dumps(selection, indent=2))
    else:
        print(f"suite: {selection['suite'] or 'none'}")
        print(f"only: {selection['only'] or '(none)'}")
        print(f"reason: {selection['reason']}")
        for note in selection['notes']:
            print(f'note: {note}')
        for path in selection['matched']:
            print(f'  {path}')
    return 0


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest='command', required=True)
    for name in ('run', 'status', 'lock', 'unlock', 'recover', 'review', 'log', 'affected'):
        command = sub.add_parser(name)
        if name in ('run', 'status'):
            command.add_argument('--inventory', type=Path, default=ROOT / 'bench.local.toml')
            command.add_argument('--cli', type=Path)
        if name != 'affected':
            command.add_argument('--lock-path', type=Path, help='absolute shared lock; run folders sit beside it')
        if name in ('recover', 'review', 'log'):
            command.add_argument('run')
        if name == 'run':
            command.add_argument('--suite', choices=SUITES, default=None)
            command.add_argument('--only', help='pytest -k selection expression')
            command.add_argument('--affected', metavar='BASE',
                                 help='select suite and cases from git changes against BASE')
            command.add_argument('--worktree', action='store_true',
                                 help='with --affected, include uncommitted working-tree changes')
            command.add_argument('--probe-async', type=Path)
            command.add_argument('--probe-link', type=Path)
            command.add_argument('--stack-baseline', type=Path, default=HIL / 'stack_baseline.json')
            command.add_argument('--ota-baseline', type=Path)
            command.add_argument('--ota-candidate', type=Path)
            command.add_argument('--build-host', action='store_true',
                                 help='validate and build Windows host tools while holding the bench lock')
            command.add_argument('--ci-result', type=Path,
                                 help='write the bench outcome and exact report directory as JSON')
        if name == 'log':
            command.add_argument('--write', action='store_true')
            command.add_argument('--note', default='')
        if name == 'affected':
            command.add_argument('base', help='git base revision (compared via BASE...HEAD)')
            command.add_argument('--worktree', action='store_true',
                                 help='include uncommitted working-tree changes')
            command.add_argument('--json', action='store_true')
    args = parser.parse_args(argv)
    if args.command == 'run':
        if bool(args.ota_baseline) != bool(args.ota_candidate):
            parser.error('--ota-baseline and --ota-candidate must be supplied together')
        if args.affected and (args.suite is not None or args.only is not None):
            parser.error('--affected cannot be combined with --suite or --only')
        if args.worktree and not args.affected:
            parser.error('--worktree requires --affected')
        if args.suite is None and not args.affected:
            args.suite = 'bare'
    try:
        if args.command in ('lock', 'unlock'):
            path = bench_lock_path(args.lock_path)
            owner = BenchLock(path).clear_stale() if args.command == 'unlock' else read_lock(path)
            print(json.dumps(dict(path=str(path), owner=owner.to_dict() if owner else None,
                                  recovery_pending=recovery_path(path).exists()), indent=2))
            return 0
        return {'run': run, 'status': status, 'review': review, 'log': log,
                'recover': recover, 'affected': affected_cmd}[args.command](args)
    except (OSError, ValueError, RuntimeError, KeyError, TypeError, AssertionError, subprocess.SubprocessError) as exc:
        print(f'ERROR {exc}', file=sys.stderr)
        return 3


if __name__ == '__main__':
    sys.exit(main())
