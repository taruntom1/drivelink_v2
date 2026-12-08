"""pytest HIL harness configuration, marker validation, deferral tracking, and fixtures."""
from __future__ import annotations

from dataclasses import dataclass
from pathlib import Path
import re
import sys

import pytest

HIL_DIR = Path(__file__).resolve().parent
HOST_TEST_DIR = HIL_DIR.parent
REPO_ROOT = HIL_DIR.parents[2]
_TESTS_DIR = (HIL_DIR / 'tests').resolve()

if str(HOST_TEST_DIR) not in sys.path:
    sys.path.insert(0, str(HOST_TEST_DIR))

from bench import (  # noqa: E402
    BenchLock,
    BenchLockError,
    Device,
    Inventory,
    Vdev,
    as_endpoint,
    capture as capture_console,
    load_inventory,
    preflight,
    preserve_layout,
    read_json,
    Snapshot,
    write_json,
)

from bench.lock import bench_lock_path, delegated_owner, recovery_path, require_recovered
from bench.safety import checked_board, verify_snapshot

VALID_IMAGES = ('normal', 'bench', 'hil-app', 'aux-spi', 'aux-i2c')
VALID_TARGETS = ('vdev', 'bench')
_HIL_KWARGS = frozenset({'needs', 'image', 'drives', 'checklist', 'targets', 'pool'})


@dataclass
class BenchContext:
    target: str
    cli_path: str
    vdev_path: str | None
    probe_async: str | None
    probe_link: str | None
    inventory: Inventory | None
    protocol_port: str | None
    console_port: str | None
    aux_console_port: str | None
    image: str
    evidence_root: Path
    ota_baseline: str | None
    ota_candidate: str | None
    confirm_pins: bool
    allow_powered: bool


class EvidenceRecorder:
    """Per-test evidence directory, metrics, registered artifacts, and runtime deferral."""

    def __init__(self, directory: Path, nodeid: str, checklist: tuple[str, ...], config: pytest.Config):
        self.dir = directory
        self.dir.mkdir(parents=True, exist_ok=True)
        self.nodeid = nodeid
        self.checklist = list(checklist)
        self._config = config
        self.metrics: dict[str, object] = {}
        self.files: list[str] = []

    def path(self, name: str) -> Path:
        target = self.dir / name
        target.parent.mkdir(parents=True, exist_ok=True)
        rel = str(target.relative_to(self.dir))
        if rel not in self.files:
            self.files.append(rel)
        return target

    def metric(self, key: str, value: object) -> None:
        self.metrics[key] = value

    def register(self, file_path: Path | str) -> Path:
        p = Path(file_path)
        try:
            entry = str(p.relative_to(self.dir))
        except ValueError:
            entry = str(p)
        if entry not in self.files:
            self.files.append(entry)
        return p

    def defer(self, reason: str) -> None:
        self._config._hil_deferred.append(
            {
                'nodeid': self.nodeid,
                'reasons': [reason],
                'needs': [],
                'image': self._config.getoption('--image'),
                'drives': [],
                'checklist': self.checklist,
            }
        )
        pytest.skip(f'DEFERRED: {reason}')

    def flush(self) -> None:
        write_json(
            self.dir / 'evidence.json',
            {
                'nodeid': self.nodeid,
                'checklist': self.checklist,
                'metrics': self.metrics,
                'files': self.files,
            },
        )


class ConsoleHelper:
    """Wrapper around bench.console.capture that binds evidence paths and checks port availability."""

    def __init__(self, port: str, evidence: EvidenceRecorder, default_name: str):
        self.port = port
        self._evidence = evidence
        self._default_name = default_name

    def capture(self, *, seconds: float | None = None, stop=None, name: str | None = None) -> str:
        log_path = self._evidence.path(name or self._default_name)
        return capture_console(self.port, seconds=seconds, stop=stop, path=log_path)


def _as_str_tuple(value: object, field_name: str, nodeid: str) -> tuple[str, ...]:
    if isinstance(value, str):
        raise pytest.UsageError(f'{nodeid}: @pytest.mark.hil {field_name} must be a tuple/list of strings, not str')
    if not isinstance(value, (tuple, list)) or not all(isinstance(v, str) and v for v in value):
        raise pytest.UsageError(f'{nodeid}: @pytest.mark.hil {field_name} must be a tuple/list of non-empty strings')
    return tuple(value)


def _sanitize_nodeid(nodeid: str) -> str:
    return re.sub(r'[^A-Za-z0-9._-]+', '_', nodeid).strip('_') or 'test'


def pytest_addoption(parser: pytest.Parser) -> None:
    group = parser.getgroup('hil', 'DriveLink HIL harness options')
    group.addoption('--target', choices=VALID_TARGETS, default='vdev', help='Test target: vdev or bench')
    group.addoption('--cli', default=None, help='Path to drivelink-cli binary')
    group.addoption('--vdev', default=None, help='Path to drivelink-vdev binary (vdev target only)')
    group.addoption('--probe-async', default=None, help='Optional path to async_probe binary')
    group.addoption('--probe-link', default=None, help='Optional path to link_probe binary')
    group.addoption('--inventory', default=None, help='Path to bench.local.toml (bench target)')
    group.addoption('--hil-collect', default=None, help='Export collected HIL metadata to JSON')
    group.addoption('--inventory-sha', default=None, help='Inventory SHA-256 verified by the runner')
    group.addoption('--image-sha', default=None, help='Expected full running ELF SHA for runner-managed tests')
    group.addoption('--image-slot', type=int, default=None, help='Expected active slot for runner-managed tests')
    group.addoption('--run-snapshot', default=None, help='Runner recovery snapshot for between-case checks')
    group.addoption('--image', choices=VALID_IMAGES, default='normal', help='Active firmware image on the bench board')
    group.addoption('--evidence', default=None, help='Directory to store test evidence and deferred.json')
    group.addoption(
        '--confirm-pins',
        action='store_true',
        help='Confirm per-run bare-board pin driving for direct pytest',
    )
    group.addoption(
        '--allow-powered',
        action='store_true',
        help='Permit running against an inventory with driver_supply=true or motor=true (interactive TTY only)',
    )
    group.addoption(
        '--lock-held',
        action='store_true',
        help='Verify the parent runner owns the shared bench lock',
    )
    group.addoption('--lock-path', default=None, help='Override bench lock path (default build/hil/bench.lock)')
    group.addoption('--ota-baseline', default=None, help='Baseline firmware .bin for bench OTA test')
    group.addoption('--ota-candidate', default=None, help='Candidate firmware .bin for bench OTA test')


def pytest_configure(config: pytest.Config) -> None:
    config._hil_deferred = []
    config._hil_inventory = None
    config._hil_stale_takeover = None
    config._hil_results = {}
    config._hil_guard_errors = {}
    config._hil_owner = None

    if config.getoption('--allow-powered') and not sys.stdin.isatty():
        raise pytest.UsageError('--allow-powered requires an interactive terminal')

    if config.getoption('--target') == 'bench':
        inv_opt = config.getoption('--inventory')
        inv_path = Path(inv_opt) if inv_opt else (REPO_ROOT / 'bench.local.toml')
        try:
            inventory = load_inventory(inv_path)
        except (OSError, ValueError) as exc:
            raise pytest.UsageError(f'failed to load bench inventory {inv_path}: {exc}') from exc
        if inventory.is_powered() and not config.getoption('--allow-powered'):
            raise pytest.UsageError(
                'inventory declares driver_supply=true or motor=true; pass --allow-powered at an interactive terminal'
            )
        config._hil_inventory = inventory
        if config.getoption('--lock-held'):
            try:
                path = bench_lock_path(config.getoption('--lock-path'))
                config._hil_owner = delegated_owner(path)
                if inventory.sha256 != config.getoption('--inventory-sha'):
                    raise ValueError('inventory changed after runner preflight')
                if inventory.unattended_pin_reasons(()):
                    raise ValueError('runner requires an unpowered, unloaded bench')
                if (not config.getoption('--run-snapshot') or not config.getoption('--image-sha')
                        or config.getoption('--image-slot') not in (0, 1)):
                    raise ValueError('runner requires a recovery snapshot and active image identity')
                record = read_json(recovery_path(path))
                if (record['inventory_sha'] != inventory.sha256 or record['slot'] != config.getoption('--image-slot')
                        or Path(record['run']) / 'snapshot.json' != Path(config.getoption('--run-snapshot'))):
                    raise ValueError('runner recovery record does not match this session')
            except (ValueError, OSError, RuntimeError, KeyError) as exc:
                raise pytest.UsageError(str(exc)) from exc


def pytest_collection_modifyitems(config: pytest.Config, items: list[pytest.Item]) -> None:
    target = config.getoption('--target')
    active_image = config.getoption('--image')
    confirm_pins = config.getoption('--confirm-pins')
    inventory: Inventory | None = config._hil_inventory

    for item in items:
        item_path = Path(str(item.path)).resolve()
        if item_path.is_relative_to(_TESTS_DIR):
            continue

        marker = item.get_closest_marker('hil')
        if marker is None:
            raise pytest.UsageError(f'{item.nodeid}: HIL test is missing @pytest.mark.hil(...)')
        if marker.args:
            raise pytest.UsageError(f'{item.nodeid}: @pytest.mark.hil accepts keyword arguments only')
        unknown = set(marker.kwargs) - _HIL_KWARGS
        if unknown:
            raise pytest.UsageError(f'{item.nodeid}: unknown @pytest.mark.hil argument(s): {", ".join(sorted(unknown))}')

        needs = _as_str_tuple(marker.kwargs.get('needs', ('bare',)), 'needs', item.nodeid)
        image = marker.kwargs.get('image', 'normal')
        if not isinstance(image, str) or image not in VALID_IMAGES:
            raise pytest.UsageError(f'{item.nodeid}: invalid @pytest.mark.hil image={image!r}')
        drives = _as_str_tuple(marker.kwargs.get('drives', ()), 'drives', item.nodeid)
        checklist = _as_str_tuple(marker.kwargs.get('checklist', ()), 'checklist', item.nodeid)
        targets = _as_str_tuple(marker.kwargs.get('targets', ('vdev', 'bench')), 'targets', item.nodeid)
        if not targets or not set(targets) <= set(VALID_TARGETS):
            raise pytest.UsageError(f'{item.nodeid}: invalid @pytest.mark.hil targets={targets!r}')

        pool = marker.kwargs.get('pool')
        if pool is not None and (
                not isinstance(pool, tuple) or len(pool) != 2 or type(pool[0]) is not int
                or not isinstance(pool[1], tuple) or not 0 < pool[0] <= len(pool[1])
                or any(type(pin) is not int or not 0 <= pin <= 48 for pin in pool[1])
                or len(pool[1]) != len(set(pool[1]))):
            raise pytest.UsageError(f'{item.nodeid}: invalid @pytest.mark.hil pool={pool!r}')
        item._hil_metadata = dict(nodeid=item.nodeid, needs=needs, image=image, drives=drives,
                                  checklist=checklist, targets=targets, pool=pool)

        if target not in targets:
            item.add_marker(pytest.mark.skip(reason=f'target={target} (only for {", ".join(targets)})'))
            continue

        if target == 'bench' and inventory is not None:
            reasons: list[str] = []
            missing_tags = inventory.missing_tags(needs)
            if missing_tags:
                reasons.append('missing-tag: ' + ', '.join(missing_tags))
            if image != active_image:
                reasons.append(f'image: requires {image}, active {active_image}')
            if drives or pool:
                if config._hil_owner:
                    reasons.extend(inventory.unattended_pin_reasons(drives))
                else:
                    missing_roles = inventory.missing_drive_roles(drives)
                    if missing_roles:
                        reasons.append('missing-harness-role: ' + ', '.join(missing_roles))
                    if not confirm_pins:
                        reasons.append('pin-approval-required: pass --confirm-pins after verifying bare board')
                if pool and len(inventory.pool_pins(pool[1])) < pool[0]:
                    reasons.append(f'needs {pool[0]} eligible unconnected GPIOs for pool check')
            if reasons:
                config._hil_deferred.append(
                    {
                        'nodeid': item.nodeid,
                        'reasons': reasons,
                        'needs': list(needs),
                        'image': image,
                        'drives': list(drives),
                        'checklist': list(checklist),
                    }
                )
                item.add_marker(pytest.mark.skip(reason='DEFERRED: ' + '; '.join(reasons)))


def pytest_collection_finish(session):
    output = session.config.getoption('--hil-collect')
    if output:
        write_json(Path(output), [item._hil_metadata for item in session.items
                                  if hasattr(item, '_hil_metadata')])


@pytest.hookimpl(hookwrapper=True)
def pytest_runtest_makereport(item, call):
    result = yield
    report = result.get_result()
    item.config._hil_results.setdefault(item.nodeid, []).append({
        'phase': report.when, 'outcome': report.outcome, 'duration_s': report.duration,
        'detail': report.longreprtext[-6000:] if report.longrepr else '',
    })


def pytest_terminal_summary(terminalreporter, exitstatus: int, config: pytest.Config) -> None:
    deferred = getattr(config, '_hil_deferred', [])
    if deferred:
        terminalreporter.section('HIL deferred tests')
        for entry in deferred:
            terminalreporter.write_line(f"{entry['nodeid']}: {'; '.join(entry['reasons'])}")


def pytest_sessionfinish(session: pytest.Session, exitstatus: int) -> None:
    evidence_opt = session.config.getoption('--evidence')
    if not evidence_opt:
        return
    root = Path(evidence_opt)
    root.mkdir(parents=True, exist_ok=True)
    deferred = getattr(session.config, '_hil_deferred', [])
    write_json(
        root / 'deferred.json',
        {
            'target': session.config.getoption('--target'),
            'image': session.config.getoption('--image'),
            'deferred': deferred,
        },
    )
    write_json(
        root / 'session.json',
        {
            'target': session.config.getoption('--target'),
            'image': session.config.getoption('--image'),
            'exitstatus': int(exitstatus),
            'deferred_count': len(deferred),
            'stale_lock_takeover': getattr(session.config, '_hil_stale_takeover', None),
            'lock': session.config._hil_owner.to_dict() if session.config._hil_owner else None,
            'results': session.config._hil_results,
            'guard_errors': session.config._hil_guard_errors,
        },
    )


@pytest.fixture(scope='session')
def bench(request: pytest.FixtureRequest, tmp_path_factory: pytest.TempPathFactory):
    config = request.config
    target = config.getoption('--target')
    cli_path = config.getoption('--cli')
    if not cli_path:
        pytest.fail('--cli is required')

    evidence_opt = config.getoption('--evidence')
    evidence_root = Path(evidence_opt) if evidence_opt else tmp_path_factory.mktemp('hil-evidence')
    evidence_root.mkdir(parents=True, exist_ok=True)

    if target == 'vdev':
        vdev_path = config.getoption('--vdev')
        if not vdev_path:
            pytest.fail('--vdev is required for --target vdev')
        yield BenchContext(
            target='vdev',
            cli_path=cli_path,
            vdev_path=vdev_path,
            probe_async=config.getoption('--probe-async'),
            probe_link=config.getoption('--probe-link'),
            inventory=None,
            protocol_port=None,
            console_port=None,
            aux_console_port=None,
            image=config.getoption('--image'),
            evidence_root=evidence_root,
            ota_baseline=config.getoption('--ota-baseline'),
            ota_candidate=config.getoption('--ota-candidate'),
            confirm_pins=config.getoption('--confirm-pins'),
            allow_powered=config.getoption('--allow-powered'),
        )
        return

    inventory: Inventory = config._hil_inventory
    lock = None
    if not config._hil_owner:
        lock = BenchLock(bench_lock_path(config.getoption('--lock-path')))
        try:
            lock.acquire()
        except BenchLockError as exc:
            pytest.exit(str(exc), returncode=3)
        config._hil_stale_takeover = lock.stale_takeover

    try:
        if lock is not None:
            require_recovered(lock.path)
        protocol_port = inventory.main.protocol.resolve()

        def optional_port(spec):
            try:
                return spec.resolve() if spec else None
            except RuntimeError:
                return None

        console_port = optional_port(inventory.main.console) if inventory.has_tag('console') else None
        aux_console_port = optional_port(inventory.aux.console) if inventory.aux and inventory.has_tag('aux-pair') else None
        yield BenchContext(
            target='bench',
            cli_path=cli_path,
            vdev_path=None,
            probe_async=config.getoption('--probe-async'),
            probe_link=config.getoption('--probe-link'),
            inventory=inventory,
            protocol_port=protocol_port,
            console_port=console_port,
            aux_console_port=aux_console_port,
            image=config.getoption('--image'),
            evidence_root=evidence_root,
            ota_baseline=config.getoption('--ota-baseline'),
            ota_candidate=config.getoption('--ota-candidate'),
            confirm_pins=config.getoption('--confirm-pins'),
            allow_powered=config.getoption('--allow-powered'),
        )
    finally:
        if lock is not None:
            lock.release()


@pytest.fixture(scope='module')
def vdev(bench: BenchContext):
    if bench.target != 'vdev':
        pytest.skip('vdev fixture is only available for --target vdev')
    assert bench.vdev_path is not None
    with Vdev(bench.vdev_path) as process:
        yield process


@pytest.fixture(autouse=True)
def verify_hardware_case(request):
    config = request.config
    metadata = getattr(request.node, '_hil_metadata', None)
    if config.getoption('--target') != 'bench' or not metadata:
        yield
        return
    ctx = request.getfixturevalue('bench')
    if ctx.image == 'hil-app':
        yield
        return
    if not (config._hil_owner or metadata['drives'] or metadata['pool']):
        yield
        return
    dev = Device(ctx.cli_path, as_endpoint(ctx.protocol_port))
    snap_path = config.getoption('--run-snapshot')
    snapshot = Snapshot.from_json(read_json(snap_path)) if config._hil_owner else None

    def verify():
        try:
            _, _, ota = checked_board(dev, ctx.inventory.main.device_id)
            if snapshot:
                if (ota['elf_sha256'] != config.getoption('--image-sha')
                        or ota['running_slot'] != config.getoption('--image-slot')):
                    raise RuntimeError('unexpected active firmware or OTA slot between HIL cases')
                verify_snapshot(dev, snapshot)
        except Exception as exc:
            config._hil_guard_errors[request.node.nodeid] = str(exc)
            request.session.shouldstop = 'bench preflight or cleanup failed'
            raise

    verify()
    yield
    if snapshot:
        verify()


@pytest.fixture(scope='module')
def device(request: pytest.FixtureRequest, bench: BenchContext) -> Device:
    if bench.target == 'vdev':
        vdev_proc = request.getfixturevalue('vdev')
        dev = Device(bench.cli_path, vdev_proc.endpoint)
        dev.connect()
        return dev

    assert bench.protocol_port is not None and bench.inventory is not None
    dev = Device(bench.cli_path, as_endpoint(bench.protocol_port))
    info = dev.connect()
    expected_id = bench.inventory.main.device_id.lower()
    if info['device_id'].lower() != expected_id:
        raise RuntimeError(
            f"preflight refused wrong board {info['device_id']!r}; expected {expected_id!r}"
        )
    if info['flags'] & 11:
        raise RuntimeError(f"preflight refused dirty/invalid/safe-mode board flags={info['flags']:#x}")
    status = dev('status')
    if status['arm_state'] != 0:
        raise RuntimeError(f"preflight refused armed/faulted board arm_state={status['arm_state']}")
    return dev


@pytest.fixture
def layout(device: Device):
    info, snapshot = preflight(device)
    with preserve_layout(device, info, snapshot):
        yield info, snapshot


@pytest.fixture
def evidence(request: pytest.FixtureRequest, bench: BenchContext):
    marker = request.node.get_closest_marker('hil')
    checklist = tuple(marker.kwargs.get('checklist', ())) if marker else ()
    test_dir = bench.evidence_root / _sanitize_nodeid(request.node.nodeid)
    recorder = EvidenceRecorder(test_dir, request.node.nodeid, checklist, request.config)
    try:
        yield recorder
    finally:
        recorder.flush()


@pytest.fixture
def console(bench: BenchContext, evidence: EvidenceRecorder) -> ConsoleHelper:
    if bench.console_port is None:
        evidence.defer('missing main console port in inventory')
    assert bench.console_port is not None
    return ConsoleHelper(bench.console_port, evidence, 'console.log')


@pytest.fixture
def aux_console(bench: BenchContext, evidence: EvidenceRecorder) -> ConsoleHelper:
    if bench.aux_console_port is None:
        evidence.defer('missing aux console port in inventory')
    assert bench.aux_console_port is not None
    return ConsoleHelper(bench.aux_console_port, evidence, 'aux_console.log')
