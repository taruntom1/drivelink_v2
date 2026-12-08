"""Snapshot, restore and verify a smoke test's saved layout and settings."""
from contextlib import contextmanager
from dataclasses import asdict, dataclass, field
import json
import os
from pathlib import Path
import shlex
import sys

from .endpoints import is_serial, is_vdev
from .lock import require_bench_access
from .wait import wait_until

SAFE_MODE = 8
RESTORED = 'PASS restored original layout and loop settings'
RECOVERY_SCRIPT = Path(__file__).resolve().parent.parent / 'aux_bus_bench.py'


@dataclass
class Snapshot:
    device_id: str
    instances: list[dict]
    refs: list[str]
    values: list
    temporary: list[tuple[int, str]] = field(default_factory=list)
    pending_refs: list[str] = field(default_factory=list)

    def to_json(self):
        """Return the recovery record as a JSON-compatible object."""
        data = asdict(self)
        if not self.pending_refs:
            del data['pending_refs']
        return data

    @classmethod
    def from_json(cls, data):
        """Read a decoded recovery record, including records from older smokes."""
        return cls(data['device_id'], data['instances'], data['refs'], data['values'],
                   [tuple(item) for item in data['temporary']], list(data.get('pending_refs', ())))


def preflight(cli, *, extra_refs=(), stall_ms=0, allow_existing_layout=False):
    info = cli.connect()
    if is_serial(cli.endpoint) and not is_vdev(info):
        # A physical board: refuse while another process owns the bench or a
        # runner recovery is pending, before any change.
        require_bench_access()
    assert not info['flags'] & 11, 'pending edits, invalid layout or safe mode'
    status = cli('status')
    assert not status['flags'] & 8, 'unsaved params'
    original = cli('instances')
    if not allow_existing_layout:
        assert all(x['type'] == 5 for x in original), 'requires an original loops-only layout'
        assert all(not g['configured'] for g in cli('groups')['groups']), 'requires idle groups'
    # Last, and only while disarmed: the monitor watches loops only while
    # armed, so a disarmed 10 ms stall changes nothing.
    if stall_ms:
        assert status['arm_state'] == 0, 'requires a disarmed device'
        if cli.refused('bench-stall', 0, 10):
            sys.exit('motor_smoke.py: error: --stall needs the bench stall: a CONFIG_CORE_BENCH_CRASH=y '
                     'firmware or a vdev with --allow-crash; no configuration was changed')
    refs = [f"5:{loop['id']}:1" for loop in info['loops']] + ['0:0:4']
    refs = list(dict.fromkeys([*refs, *extra_refs]))
    return info, Snapshot(info['device_id'], original, refs, cli('get', *refs)['typed_values'])


def layout_keys(rows):
    return {(row['type'], row['instance'], row['loop'], row['label']) for row in rows}


def require_saved_layout(cli, snapshot):
    info = cli('info')
    if info['device_id'] != snapshot.device_id or info['flags'] & SAFE_MODE:
        raise RuntimeError('original board did not return in normal mode')
    active = cli('instances')
    if layout_keys(active) != layout_keys(snapshot.instances):
        raise RuntimeError(f'layout differs from the recovery record: {active}')
    values = cli('get', *snapshot.refs)['typed_values']
    if values != snapshot.values or cli('status')['arm_state'] != 0:
        raise RuntimeError('original settings or disarmed state could not be verified')
    if any(group['configured'] for group in cli('groups')['groups']):
        raise RuntimeError('subscription or command groups are still configured')


def restore(cli, snapshot, *, allow_safe_mode=False, message=RESTORED, abort_capture=False):
    info = cli.connect()
    if info['device_id'] != snapshot.device_id:
        raise RuntimeError(f"wrong board ({info['device_id']}); expected {snapshot.device_id}")
    safe_mode = bool(info['flags'] & SAFE_MODE)
    if safe_mode and not allow_safe_mode:
        raise RuntimeError('board entered safe mode; use the explicit recovery command')

    errors = []

    def attempt(*command):
        try:
            cli(*command)
            return True
        except Exception as exc:
            errors.append(f"{' '.join(map(str, command))}: {exc}")
            return False

    try:
        attempt('disarm')
        if not safe_mode:
            if abort_capture:
                attempt('capture-abort')
            for group in cli('groups')['groups']:
                if group['configured']:
                    command = 'sub-clear' if group['kind'] == 'subscription' else 'cmd-clear'
                    attempt(command, group['id'])
        # Fault is latched while the outputs are disarmed. Keep the latch
        # for diagnosis until the restoration reboot.
        wait_until(lambda: cli('status')['arm_state'] in (0, 2), 'disarmed or faulted state before restoration')
        if not attempt('discard'):
            raise RuntimeError('could not confirm pending edits were discarded')

        original = layout_keys(snapshot.instances)
        pending = cli('instances', 'pending')
        extra = layout_keys(pending) - original
        temporary = snapshot.temporary
        if not original.issubset(layout_keys(pending)) or any((t, label) not in temporary for t, _, _, label in extra):
            raise RuntimeError(f'unexpected saved layout; inspect instances before restoring: {pending}')
        for type_id, label in reversed(temporary):
            for t, instance, _, name in extra:
                if (t, name) == (type_id, label):
                    attempt('remove', type_id, instance)
        settings = dict(zip(snapshot.refs, snapshot.values, strict=True))
        pending_refs = snapshot.pending_refs
        for refs in ([ref for ref in settings if ref not in pending_refs], pending_refs):
            if refs:
                attempt('set', *(f'{ref}={_setting(settings[ref])}' for ref in refs))

        # A failed response may have applied the mutation. Reconcile the
        # complete pending state before committing anything to flash.
        if layout_keys(cli('instances', 'pending')) != original:
            raise RuntimeError('could not stage the original layout')
        if cli('get-pending', *snapshot.refs)['typed_values'] != snapshot.values:
            raise RuntimeError('could not stage the original settings')
        cli('save')
        cli('exit-safe-mode' if safe_mode else 'reboot')
        cli.connect()
        require_saved_layout(cli, snapshot)
    except Exception as exc:
        for error in errors:
            exc.add_note(error)
        raise
    if message:
        print(message, flush=True)


def save_recovery(path, snapshot):
    path.parent.mkdir(parents=True, exist_ok=True)
    with path.open('x', encoding='utf-8') as stream:
        json.dump(snapshot.to_json(), stream, indent=2)
        stream.flush()
        os.fsync(stream.fileno())


def recovery_instruction(script, cli, path):
    command = [sys.executable, str(Path(script).resolve()), '--cli', str(Path(cli.cli_path).resolve()),
               '--endpoint', cli.endpoint, '--restore', str(path.resolve())]
    if os.name == 'nt':
        argv = '& ' + ' '.join("'" + arg.replace("'", "''") + "'" for arg in command)
    else:
        argv = shlex.join(command)
    return (f'Recovery record retained at {path.resolve()}. Keep the bench pins disconnected. '
            f'Reconnect the recorded board (serial boot recovery if needed), then run:\n{argv}\n'
            'The command verifies the board identity, restores the saved layout/rates, '
            'and exits safe mode only after the restored layout is saved.')



def _setting(value):
    return str(value).lower() if isinstance(value, bool) else value


@contextmanager
def preserve_layout(cli, info, snapshot, *, recovery_file=None, message=RESTORED, abort_capture=False):
    """Write serial recovery evidence before mutation and always verify cleanup.

    A serial PTY on vdev uses the same restore logic without needing a record.
    Pass a path to retain the script's existing recovery-file option.
    """
    path = recovery_file
    if path is None and is_serial(cli.endpoint) and not is_vdev(info):
        managed = os.environ.get('DRIVELINK_HIL_LAYOUT_RECOVERY')
        path = Path(managed) if managed else Path('build') / f'bench-recovery-{snapshot.device_id}.json'
    if path is not None:
        try:
            save_recovery(path, snapshot)
        except FileExistsError:
            print(recovery_instruction(RECOVERY_SCRIPT, cli, path), file=sys.stderr, flush=True)
            raise

    try:
        yield
    finally:
        failure = sys.exception()
        try:
            restore(cli, snapshot, message=message, abort_capture=abort_capture)
        except BaseException as cleanup:
            if path is not None:
                print(recovery_instruction(RECOVERY_SCRIPT, cli, path), file=sys.stderr, flush=True)
            if failure is None:
                raise
            failure.add_note(f'Cleanup also failed: {cleanup}')
            for note in getattr(cleanup, '__notes__', ()):
                failure.add_note(note)
        else:
            if path is not None:
                path.unlink()
