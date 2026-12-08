"""Read-only preflight and layout checks shared by the runner and pytest."""
from .endpoints import is_vdev
from .layout import Snapshot, layout_keys


def checked_board(device, expected_id):
    info = device.connect()
    if is_vdev(info) or info['device_id'].lower() != expected_id.lower():
        raise RuntimeError(f"expected physical board {expected_id}, got {info['device_id']}")
    if info['flags'] & 11 or not info['flags'] & 4 or info['link_trial_ms']:
        raise RuntimeError('requires a saved layout with no pending changes, safe mode, or link trial')
    status = device('status')
    if status['arm_state'] != 0 or status['flags'] & (8 | 16):
        raise RuntimeError('requires a disarmed board with no dirty settings or active test generator')
    instances = device('instances')
    if not instances or any(row['type'] != 5 for row in instances):
        raise RuntimeError('requires a loops-only layout')
    if any(group['configured'] for group in device('groups')['groups']):
        raise RuntimeError('requires idle groups')
    capture = device('capture-status')
    if capture['state'] != 'idle' or capture['configured']:
        raise RuntimeError('requires idle, unconfigured capture')
    ota = device('ota-status')
    if (ota['state'] != 0 or ota['pending_confirm']
            or ota['running_slot'] not in (0, 1) or ota['boot_slot'] != ota['running_slot']):
        raise RuntimeError('requires an idle OTA state and a confirmed active boot slot')
    return info, instances, ota


def values(device, refs):
    # Keep descriptor-driven batches well within the wire request bound.
    return [value for start in range(0, len(refs), 16)
            for value in device('get', *refs[start:start + 16])['typed_values']]


def snapshot_board(device, info, instances):
    refs = [f"{kind}:{instance}:{item['id']}"
            for kind, instance in [(0, 0), *((5, row['instance']) for row in instances)]
            for item in device('items', kind) if item['kind'] == 0]
    return Snapshot(info['device_id'], instances, refs, values(device, refs))


def verify_snapshot(device, snapshot):
    if layout_keys(device('instances')) != layout_keys(snapshot.instances):
        raise RuntimeError('layout differs from the recovery record')
    if values(device, snapshot.refs) != snapshot.values:
        raise RuntimeError('settings differ from the recovery record')
