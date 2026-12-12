"""Offline unit tests for descriptor-driven conformance (host/test/hil/_conformance.py)."""
from __future__ import annotations

import json
from pathlib import Path
from types import SimpleNamespace

import pytest

import bench.layout
from bench.cli import CliError
from bench.layout import Snapshot, layout_keys
from bench.lock import LOCK_ENV
from hil import _conformance as conf

RECOVERY_ENV = 'DRIVELINK_HIL_LAYOUT_RECOVERY'


@pytest.fixture(autouse=True)
def _isolated_bench_paths(tmp_path, monkeypatch):
    """Keep the shared bench lock, recovery records and build/ out of the real tree."""
    monkeypatch.setenv(LOCK_ENV, str(tmp_path / 'bench.lock'))
    monkeypatch.setenv(RECOVERY_ENV, str(tmp_path / 'layout-recovery.json'))
    monkeypatch.chdir(tmp_path)
    return tmp_path


def _item(
    item_id: int,
    name: str,
    vtype: int,
    *,
    kind: int = conf.KIND_PARAM,
    flags: int = conf.FLAG_PERSIST,
    default_bits: int = 0,
    min_bits: int = 0,
    max_bits: int = 0,
    has_min: bool = False,
    has_max: bool = False,
    ref: str = '',
    args: list[dict] | None = None,
    results: list[dict] | None = None,
    blob_direction: int = conf.BLOB_NONE,
) -> dict:
    return {
        'id': item_id,
        'kind': kind,
        'value_type': vtype,
        'flags': flags,
        'min_bits': min_bits,
        'max_bits': max_bits,
        'default_bits': default_bits,
        'has_min': has_min,
        'has_max': has_max,
        'name': name,
        'unit': '',
        'description': '',
        'ref': ref,
        'runs_in': 0,
        'blob_direction': blob_direction,
        'args': args or [],
        'results': results or [],
        'is_source': bool(flags & conf.FLAG_SOURCE),
    }


class FakeDevice:
    """Stateful fake matching drivelink-cli JSON responses for conformance unit tests."""

    def __init__(self, types: list[dict], items: dict[int, list[dict]], enums: dict[tuple[int, int], list[dict]], *, is_vdev: bool = True):
        self.cli_path = 'fake-cli'
        self.endpoint = 'tcp://127.0.0.1:8765' if is_vdev else 'serial://COM99'
        self._is_vdev = is_vdev
        self._types = types
        self._items = items
        self._enums = enums
        self._loops = [
            {'id': 0, 'name': 'fast', 'rate_hz': 1000, 'flags': 1, 'realtime': True},
            {'id': 1, 'name': 'slow', 'rate_hz': 100, 'flags': 0, 'realtime': False},
        ]
        self._saved_instances: dict[tuple[int, int], dict] = {
            (5, 0): {'type': 5, 'instance': 0, 'loop': 255, 'state': 0, 'label': 'fast'},
            (5, 1): {'type': 5, 'instance': 1, 'loop': 255, 'state': 0, 'label': 'slow'},
        }
        self._saved_values: dict[tuple[int, int], dict[int, int]] = {
            (5, 0): {1: 1000},
            (5, 1): {1: 100},
        }
        self._system_saved = {4: 200}
        self._pending_instances: dict[tuple[int, int], dict] | None = None
        self._pending_values: dict[tuple[int, int], dict[int, int]] | None = None
        self._next_inst: dict[int, int] = {}
        self.calls: list[tuple] = []
        self.action_outcomes: dict[tuple[int, int], tuple[int, dict]] = {}
        self.unregistered_types: set[int] = set()
        self.add_refusals: dict[int, tuple[int, int]] = {}
        # Called with each command before it runs; may raise to simulate a failure.
        self.hook = None

    def connect(self, timeout=20, probe='info'):
        return self('info')

    def reboot(self, save=True, *, probe='info'):
        if save:
            self('save')
        return self('reboot')

    def _ensure_pending(self) -> None:
        if self._pending_instances is None:
            self._pending_instances = {k: dict(v) for k, v in self._saved_instances.items()}
            self._pending_values = {k: dict(v) for k, v in self._saved_values.items()}

    def _item_map(self, type_id: int) -> dict[int, dict]:
        return {it['id']: it for it in self._items.get(type_id, [])}

    def _clamp(self, item: dict, raw_text: str) -> int:
        vt = item['value_type']
        if vt == conf.TYPE_BOOL:
            if raw_text not in ('true', 'false', '0', '1'):
                raise CliError(('set',), 2, None, 'bad bool', 'usage')
            return 1 if raw_text in ('true', '1') else 0
        if vt == conf.TYPE_ENUM:
            entries = self._enums.get((item['_type_id'], item['id']), [])
            for e in entries:
                if e['name'] == raw_text or str(e['value']) == raw_text:
                    return e['value']
            raise CliError(('set',), 2, None, f'invalid enum {raw_text}', 'usage')
        if vt == conf.TYPE_F32:
            val = float(raw_text)
            if item.get('has_min'):
                m = float(conf.decode_bits(conf.TYPE_F32, item['min_bits']))
                if val < m:
                    return item['min_bits']
            if item.get('has_max'):
                mx = float(conf.decode_bits(conf.TYPE_F32, item['max_bits']))
                if val > mx:
                    return item['max_bits']
            return conf.encode_bits(conf.TYPE_F32, val)
        val = int(raw_text)
        if item.get('has_min'):
            m = int(conf.decode_bits(vt, item['min_bits']))
            if val < m:
                return item['min_bits']
        if item.get('has_max'):
            mx = int(conf.decode_bits(vt, item['max_bits']))
            if val > mx:
                return item['max_bits']
        return conf.encode_bits(vt, val)

    def _parse_ref(self, ref: str) -> tuple[int, int, int]:
        t, i, it = ref.split(':')
        return int(t), int(i), int(it)

    def _reject(self, result: int, detail: int, msg: str) -> dict:
        return {'ok': False, 'error': msg, 'exit_code': 5, 'result': result, 'detail': detail}

    def outcome(self, *command, timeout=None):
        if self.hook is not None:
            self.hook(command)
        self.calls.append(tuple(command))
        if command[0] == 'action':
            tid, inst, act_id = self._parse_ref(command[1])
            code, payload = self.action_outcomes.get((tid, act_id), (0, {'values': [0], 'blob_hex': ''}))
            if code == 0:
                it = self._item_map(tid)[act_id]
                tv = payload.get('typed_values')
                if tv is None:
                    tv = [0] * len(it.get('results', []))
                return 0, {'ok': True, 'data': {'values': payload.get('values', []), 'blob_hex': '', 'typed_values': tv}}
            return 5, {'ok': False, 'error': 'rejected', 'exit_code': 5, 'result': payload['result'], 'detail': payload['detail']}
        if command[0] == 'add':
            tid = int(command[1])
            if tid in self.unregistered_types:
                return 5, self._reject(1, conf.DETAIL_UNKNOWN_TYPE, 'unknown type')
            if tid in self.add_refusals:
                return 5, self._reject(*self.add_refusals[tid], 'refused')
            return 0, {'ok': True, 'data': self._call(*command)}
        raise AssertionError(f'unexpected outcome command: {command}')

    def _referenced(self, key: tuple[int, int]) -> bool:
        wiring = (key[0] << 8) | key[1]
        for other, values in (self._pending_values or {}).items():
            if other == key or other[0] == 5:
                continue
            for it in self._items[other[0]]:
                if it['kind'] == conf.KIND_PARAM and it.get('ref') and values.get(it['id']) == wiring:
                    return True
        return False

    def __call__(self, *command, code=0, timeout=None):
        if self.hook is not None:
            self.hook(command)
        return self._call(*command, code=code)

    def _call(self, *command, code=0):
        self.calls.append(command)
        cmd = command[0]
        if cmd == 'info':
            return {
                'device_id': '02444c000001',
                'firmware_version': '0.3.2-vdev' if self._is_vdev else '0.3.2',
                'flags': 0,
                'loops': self._loops,
            }
        if cmd == 'status':
            return {'arm_state': 0, 'flags': 0}
        if cmd == 'groups':
            return {'groups': []}
        if cmd == 'types':
            return self._types
        if cmd == 'items':
            tid = int(command[1])
            items = self._items[tid]
            for it in items:
                it['_type_id'] = tid
            return items
        if cmd == 'enums':
            return self._enums.get((int(command[1]), int(command[2])), [])
        if cmd == 'instances':
            src = self._pending_instances if (len(command) == 2 and command[1] == 'pending' and self._pending_instances is not None) else self._saved_instances
            return list(src.values())
        if cmd == 'add':
            self._ensure_pending()
            assert self._pending_instances is not None and self._pending_values is not None
            tid, label, loop_id = int(command[1]), str(command[2]), int(command[3])
            inst = self._next_inst.get(tid, 0)
            self._next_inst[tid] = inst + 1
            self._pending_instances[(tid, inst)] = {'type': tid, 'instance': inst, 'loop': loop_id, 'state': 0, 'label': label}
            self._pending_values[(tid, inst)] = {
                it['id']: it['default_bits'] & 0xFFFFFFFF
                for it in self._items[tid]
                if it['kind'] == conf.KIND_PARAM
            }
            return {'instance': inst, 'pending_reboot': True}
        if cmd == 'remove':
            self._ensure_pending()
            assert self._pending_instances is not None and self._pending_values is not None
            key = (int(command[1]), int(command[2]))
            if key not in self._pending_instances:
                raise CliError(command, 5, self._reject(1, 26, 'no instance'), '', 'unexpected CLI result')
            if self._referenced(key):
                raise CliError(command, 5, self._reject(1, 27, 'referenced'), '', 'unexpected CLI result')
            del self._pending_instances[key]
            del self._pending_values[key]
            return {'pending_reboot': True}
        if cmd in ('get', 'get-pending'):
            refs = command[1:]
            assert len(refs) <= conf.MAX_BATCH_REFS, f'batch too large: {len(refs)}'
            src_vals = self._pending_values if (cmd == 'get-pending' and self._pending_values is not None) else self._saved_values
            vals = []
            for r in refs:
                tid, inst, iid = self._parse_ref(r)
                if tid == 0:
                    vals.append(self._system_saved[iid])
                else:
                    vals.append(src_vals[(tid, inst)][iid])
            return {'result': 0, 'pending_reboot': False, 'values': vals, 'typed_values': vals}
        if cmd == 'set':
            pairs = command[1:]
            assert len(pairs) <= conf.MAX_BATCH_REFS, f'batch too large: {len(pairs)}'
            out_vals = []
            domains = set()
            for expr in pairs:
                ref_str, val_str = expr.split('=', 1)
                tid, inst, iid = self._parse_ref(ref_str)
                if tid == 0:
                    domains.add(('system', 0))
                    self._system_saved[iid] = int(val_str)
                    out_vals.append(int(val_str))
                    continue
                item = self._item_map(tid)[iid]
                item['_type_id'] = tid
                if item['flags'] & conf.FLAG_READ_ONLY:
                    assert code == 5
                    return self._reject(conf.RESULT_INVALID_ARGUMENT, conf.DETAIL_READ_ONLY, 'read only')
                is_pending_inst = self._pending_instances is not None and (tid, inst) in self._pending_instances and (tid, inst) not in self._saved_instances
                if is_pending_inst or (item['flags'] & conf.FLAG_REBOOT):
                    domains.add(('pending', 0))
                else:
                    domains.add(('loop', self._saved_instances[(tid, inst)]['loop']))
                if len(domains) > 1:
                    raise AssertionError(f'CrossLoopBatch detected: {domains}')
                try:
                    bits = self._clamp(item, val_str)
                except CliError as exc:
                    if code == exc.exit_code:
                        return {'ok': False, 'error': exc.stderr_tail, 'exit_code': exc.exit_code}
                    raise
                if (item['flags'] & conf.FLAG_GPIO) and bits == conf.RESERVED_TEST_GPIO:
                    assert code == 5
                    return self._reject(conf.RESULT_INVALID_ARGUMENT, conf.DETAIL_GPIO_NOT_ALLOWED, 'reserved gpio')
                if item.get('ref') and bits == conf.INVALID_WIRING_REF:
                    assert code == 5
                    return self._reject(conf.RESULT_INVALID_ARGUMENT, conf.DETAIL_BAD_REF, 'bad ref')
                if (item['flags'] & conf.FLAG_SOURCE) and bits == conf.INVALID_SOURCE_REF:
                    assert code == 5
                    return self._reject(conf.RESULT_INVALID_ARGUMENT, conf.DETAIL_BAD_REF, 'bad source')
                if ('pending', 0) in domains:
                    self._ensure_pending()
                    assert self._pending_values is not None
                    self._pending_values[(tid, inst)][iid] = bits
                else:
                    self._saved_values[(tid, inst)][iid] = bits
                out_vals.append(bits)
            return {'result': 0, 'pending_reboot': ('pending', 0) in domains, 'values': out_vals, 'typed_values': out_vals}
        if cmd == 'save':
            return {'ok': True, 'result': 0}
        if cmd == 'reboot':
            if self._pending_instances is not None and self._pending_values is not None:
                # Non-persistent params revert to defaults on reboot.
                rebuilt_vals: dict[tuple[int, int], dict[int, int]] = {}
                for key, inst_vals in self._pending_values.items():
                    tid = key[0]
                    if tid == 5:
                        rebuilt_vals[key] = dict(inst_vals)
                        continue
                    imap = self._item_map(tid)
                    rebuilt_vals[key] = {
                        iid: (val if (imap[iid]['flags'] & conf.FLAG_PERSIST) else (imap[iid]['default_bits'] & 0xFFFFFFFF))
                        for iid, val in inst_vals.items()
                    }
                self._saved_instances = self._pending_instances
                self._saved_values = rebuilt_vals
                self._pending_instances = None
                self._pending_values = None
            return self._call('info')
        if cmd == 'discard':
            self._pending_instances = None
            self._pending_values = None
            return {'ok': True, 'result': 0}
        if cmd == 'disarm':
            return {'ok': True, 'result': 0}
        raise AssertionError(f'unhandled fake CLI command: {command}')


def _sample_catalog():
    types = [
        {'type': 0, 'loop_mask': 0, 'name': 'system'},
        {'type': 5, 'loop_mask': 0, 'name': 'loop'},
        {'type': 0x70, 'loop_mask': 1, 'name': 'actuator.mock'},
        {'type': 0x71, 'loop_mask': 1, 'name': 'feedback.mock'},
        {'type': 0x20, 'loop_mask': 1, 'name': 'controller.cascade_pid'},
        {'type': 0x21, 'loop_mask': 1, 'name': 'actuator.pwm_dir'},
        {'type': 0x30, 'loop_mask': 2, 'name': 'imu.bno055'},
        {'type': 0x42, 'loop_mask': 3, 'name': 'bus.sim'},
        {'type': 0x48, 'loop_mask': 3, 'name': 'link.aux'},
        {'type': 0x24, 'loop_mask': 1, 'name': 'actuator.aux_pwm_dir'},
        {'type': 0x73, 'loop_mask': 3, 'name': 'fusion.mock'},
    ]
    # Include >64 params on actuator.mock to exercise MAX_BATCH_REFS chunking.
    act_items = [
        _item(1, 'tau_s', conf.TYPE_F32, default_bits=conf.encode_bits(conf.TYPE_F32, 0.1),
              min_bits=conf.encode_bits(conf.TYPE_F32, 0.01), max_bits=conf.encode_bits(conf.TYPE_F32, 10.0),
              has_min=True, has_max=True),
        _item(2, 'one_tick_delay', conf.TYPE_BOOL, default_bits=1),
        _item(3, 'readonly_cal', conf.TYPE_U16, flags=conf.FLAG_READ_ONLY, default_bits=42),
        _item(4, 'volatile_debug', conf.TYPE_U16, flags=0, default_bits=7, min_bits=0, max_bits=100, has_min=True, has_max=True),
        # Shaped like an aux pin (u8, unbounded, 255 = unset) on a type with no link ref.
        _item(5, 'channel', conf.TYPE_U8, flags=conf.FLAG_REBOOT | conf.FLAG_PERSIST, default_bits=255),
        _item(768, 'ping', conf.TYPE_BOOL, kind=conf.KIND_ACTION, flags=0, results=[{'value_type': conf.TYPE_U8, 'name': 'ok', 'unit': ''}]),
        _item(769, 'drive', conf.TYPE_BOOL, kind=conf.KIND_ACTION, flags=0, args=[{'value_type': conf.TYPE_F32, 'name': 'duty', 'unit': ''}]),
        _item(770, 'blob_act', conf.TYPE_BOOL, kind=conf.KIND_ACTION, flags=0, blob_direction=2),
    ]
    for idx in range(10, 80):
        act_items.append(_item(idx, f'extra_{idx}', conf.TYPE_U16, default_bits=5, min_bits=1, max_bits=50, has_min=True, has_max=True))

    items = {
        0x70: act_items,
        0x71: [
            _item(1, 'actuator', conf.TYPE_U32, flags=conf.FLAG_REBOOT | conf.FLAG_PERSIST, ref='actuator'),
            _item(2, 'counts_per_rev', conf.TYPE_F32, flags=conf.FLAG_REBOOT | conf.FLAG_PERSIST,
                  default_bits=conf.encode_bits(conf.TYPE_F32, 1440.0),
                  min_bits=conf.encode_bits(conf.TYPE_F32, 1.0),
                  max_bits=conf.encode_bits(conf.TYPE_F32, 100000.0),
                  has_min=True, has_max=True),
        ],
        0x20: [
            _item(1, 'actuator', conf.TYPE_U32, flags=conf.FLAG_REBOOT | conf.FLAG_PERSIST, ref='actuator'),
            _item(2, 'feedback', conf.TYPE_U32, flags=conf.FLAG_REBOOT | conf.FLAG_PERSIST, ref='feedback'),
            _item(16, 'mode', conf.TYPE_ENUM, default_bits=0),
            _item(768, 'reset_integrators', conf.TYPE_BOOL, kind=conf.KIND_ACTION, flags=0),
        ],
        0x21: [
            _item(1, 'pwm_pin', conf.TYPE_U8, flags=conf.FLAG_REBOOT | conf.FLAG_PERSIST | conf.FLAG_GPIO, default_bits=255),
            _item(2, 'dir_pin', conf.TYPE_U8, flags=conf.FLAG_REBOOT | conf.FLAG_PERSIST | conf.FLAG_GPIO, default_bits=255),
        ],
        0x30: [
            _item(1, 'sda_pin', conf.TYPE_U8, flags=conf.FLAG_REBOOT | conf.FLAG_PERSIST | conf.FLAG_GPIO, default_bits=255),
            _item(2, 'scl_pin', conf.TYPE_U8, flags=conf.FLAG_REBOOT | conf.FLAG_PERSIST | conf.FLAG_GPIO, default_bits=255),
        ],
        0x42: [
            _item(1, 'transport', conf.TYPE_ENUM, flags=conf.FLAG_REBOOT | conf.FLAG_PERSIST, default_bits=1),
        ],
        0x48: [
            _item(1, 'bus', conf.TYPE_U32, flags=conf.FLAG_REBOOT | conf.FLAG_PERSIST, ref='bus'),
            _item(2, 'node_id', conf.TYPE_U8, flags=conf.FLAG_REBOOT | conf.FLAG_PERSIST, default_bits=0, min_bits=0, max_bits=127, has_min=True, has_max=True),
            _item(3, 'nrst', conf.TYPE_U8, flags=conf.FLAG_REBOOT | conf.FLAG_PERSIST | conf.FLAG_GPIO, default_bits=255),
        ],
        0x24: [
            _item(1, 'pwm_pin', conf.TYPE_U8, flags=conf.FLAG_REBOOT | conf.FLAG_PERSIST, default_bits=255),
            _item(2, 'dir_pin', conf.TYPE_U8, flags=conf.FLAG_REBOOT | conf.FLAG_PERSIST, default_bits=255),
            _item(6, 'node', conf.TYPE_U32, flags=conf.FLAG_REBOOT | conf.FLAG_PERSIST, ref='link'),
        ],
        0x73: [
            _item(1, 'feedback', conf.TYPE_U32, flags=conf.FLAG_REBOOT | conf.FLAG_PERSIST | conf.FLAG_SOURCE, default_bits=0),
        ],
    }
    enums = {
        (0x20, 16): [{'value': 0, 'name': 'open_loop'}, {'value': 1, 'name': 'velocity'}],
        (0x42, 1): [{'value': 1, 'name': 'spi'}, {'value': 2, 'name': 'i2c'}],
    }
    return types, items, enums


def test_loop_selection_and_value_codec() -> None:
    loops = [
        {'id': 1, 'realtime': False},
        {'id': 0, 'realtime': True},
    ]
    assert conf.select_loop(loops, 1)['id'] == 0
    assert conf.select_loop(loops, 2)['id'] == 1
    assert conf.select_loop(loops, 3)['id'] == 0  # prefers realtime

    bits = conf.encode_bits(conf.TYPE_F32, -1.5707964)
    assert abs(float(conf.decode_bits(conf.TYPE_F32, bits)) + 1.5707964) < 1e-6
    ibits = conf.encode_bits(conf.TYPE_I32, -12345)
    assert conf.decode_bits(conf.TYPE_I32, ibits) == -12345

    servo_limit_min = _item(
        7, 'limit_min', conf.TYPE_F32,
        default_bits=conf.encode_bits(conf.TYPE_F32, -1.5707964),
        min_bits=conf.encode_bits(conf.TYPE_F32, -6.2831855),
        max_bits=conf.encode_bits(conf.TYPE_F32, 6.2831855),
        has_min=True, has_max=True,
    )
    chosen = float(conf.decode_bits(conf.TYPE_F32, conf.choose_persisted_bits(
        servo_limit_min, enums=[], pin_iter=iter(()), aux_pin_iter=iter(range(1, 18)), companion_ref=None,
    )))
    assert chosen > -1.5707964

    # A unit param stages the named unit, never default±1 (D-87).
    unit = _item(11, 'unit', conf.TYPE_U8, flags=conf.FLAG_REBOOT | conf.FLAG_PERSIST | conf.FLAG_HW_UNIT,
                 default_bits=255, min_bits=0, max_bits=254, has_min=True, has_max=True)
    assert conf.staged_unit('bus.spi', unit) == 2
    assert conf.staged_unit('actuator.pwm_dir', unit) == 0
    assert conf.choose_persisted_bits(unit, enums=[], pin_iter=iter(()), aux_pin_iter=None, companion_ref=None,
                                      unit=conf.staged_unit('bus.spi', unit)) == 2


TEST_POLICY = {
    ('actuator.mock', 'ping'): conf.Run(),
    ('controller.cascade_pid', 'reset_integrators'): conf.Run(conf.DISARMED_REFUSAL),
}
LOOPS_ONLY = {
    (5, 0): {'type': 5, 'instance': 0, 'loop': 255, 'state': 0, 'label': 'fast'},
    (5, 1): {'type': 5, 'instance': 1, 'loop': 255, 'state': 0, 'label': 'slow'},
}


def _catalog_subset(type_ids):
    types, items, enums = _sample_catalog()
    return [t for t in types if t['type'] in (0, 5, *type_ids)], items, enums


def test_vdev_conformance_covers_all_types_chunks_batches_and_recursive_companions() -> None:
    types, items, enums = _sample_catalog()
    dev = FakeDevice(types, items, enums, is_vdev=True)
    dev.action_outcomes[(0x20, 768)] = (5, {'result': conf.RESULT_NOT_ARMED, 'detail': conf.DETAIL_WRONG_STATE})

    summary = conf.run_conformance_suite(dev, target='vdev', mode='all', action_policy=TEST_POLICY)
    tested_names = {row['name']: row for row in summary['tested']}

    assert summary['excluded'] == {}
    assert set(tested_names) == {
        'actuator.mock', 'feedback.mock', 'controller.cascade_pid',
        'actuator.pwm_dir', 'imu.bno055', 'bus.sim', 'link.aux',
        'actuator.aux_pwm_dir', 'fusion.mock',
    }
    assert summary['hostable'] == sorted(tested_names)
    assert tested_names['actuator.mock']['actions_executed'] == ['ping(ok)']
    assert tested_names['actuator.mock']['actions_skipped'] == ['drive', 'blob_act']
    assert tested_names['controller.cascade_pid']['actions_executed'] == ['reset_integrators(refused:7/46)']
    assert len(tested_names['controller.cascade_pid']['companions']) == 2
    assert len(tested_names['actuator.aux_pwm_dir']['companions']) == 2  # bus.sim + link.aux
    # Companion labels are unique across the whole suite, so one recovery record names them all.
    labels = [label for row in summary['tested'] for label in row['companions']]
    assert len(labels) == len(set(labels))
    assert dev._saved_instances == LOOPS_ONLY
    conf.check_accounting(summary, {'vdev': frozenset()})


def test_bench_pinless_and_gpio_modes_respect_exclusions_and_pin_budget() -> None:
    types, items, enums = _sample_catalog()
    dev = FakeDevice(types, items, enums, is_vdev=False)

    pinless = conf.run_conformance_suite(dev, target='bench', mode='pinless', action_policy=TEST_POLICY)
    pinless_names = {row['name'] for row in pinless['tested']}
    assert pinless_names == {'actuator.mock', 'feedback.mock', 'controller.cascade_pid', 'bus.sim', 'fusion.mock'}
    assert 'imu.bno055' in pinless['excluded']
    assert 'link.aux' in pinless['excluded']
    assert 'actuator.aux_pwm_dir' in pinless['excluded']
    assert set(pinless['not_selected']) == {'actuator.pwm_dir'}
    conf.check_accounting(pinless, {'bench': frozenset({'actuator.pwm_dir'})})  # not attempted: ignored

    gpio_too_few = conf.run_conformance_suite(dev, target='bench', mode='gpio', pins=(39,), action_policy=TEST_POLICY)
    assert gpio_too_few['tested'] == []
    assert gpio_too_few['skipped_insufficient_pins'] == {'actuator.pwm_dir': {'required': 2, 'available': 1}}
    conf.check_accounting(gpio_too_few, {'bench': frozenset()})

    gpio_ok = conf.run_conformance_suite(dev, target='bench', mode='gpio', pins=(39, 40), action_policy=TEST_POLICY)
    assert [row['name'] for row in gpio_ok['tested']] == ['actuator.pwm_dir']
    conf.check_accounting(gpio_ok, {'bench': frozenset()})


def test_type_absent_from_describe_is_recorded_and_skipped() -> None:
    dev = FakeDevice(*_catalog_subset((0x70,)), is_vdev=False)

    summary = conf.run_conformance_suite(dev, target='bench', mode='pinless', action_policy=TEST_POLICY,
                                         catalog={'actuator.mock', 'bus.sim'})
    assert [row['name'] for row in summary['tested']] == ['actuator.mock']
    assert 'bus.sim' in summary['unregistered']
    conf.check_accounting(summary, {'bench': frozenset({'bus.sim'})})


def test_accounting_rejects_unexpected_and_stale_unregistered_types() -> None:
    dev = FakeDevice(*_catalog_subset((0x42,)), is_vdev=False)
    summary = conf.run_conformance_suite(dev, target='bench', mode='pinless', action_policy=TEST_POLICY,
                                         catalog={'actuator.mock', 'bus.sim'})
    with pytest.raises(AssertionError, match='unexpectedly unregistered.*actuator.mock'):
        conf.check_accounting(summary, {'bench': frozenset()})
    # bus.sim registered here, so listing it as expected-unregistered is stale.
    with pytest.raises(AssertionError, match='drop from EXPECTED_UNREGISTERED.*bus.sim'):
        conf.check_accounting(summary, {'bench': frozenset({'actuator.mock', 'bus.sim'})})

    tampered = dict(summary, hostable=[*summary['hostable'], 'imu.ghost'])
    with pytest.raises(AssertionError, match='unaccounted types.*imu.ghost'):
        conf.check_accounting(tampered, {'bench': frozenset({'actuator.mock'})})


def test_recovery_record_lists_every_planned_instance_before_the_first_add(_isolated_bench_paths) -> None:
    dev = FakeDevice(*_catalog_subset((0x70, 0x71, 0x20, 0x42)), is_vdev=False)
    record_path = _isolated_bench_paths / 'layout-recovery.json'
    seen = []

    def hook(command):
        if command[0] == 'add' and not seen:
            seen.append(json.loads(record_path.read_text(encoding='utf-8')))

    dev.hook = hook
    summary = conf.run_conformance_suite(dev, target='bench', mode='pinless', action_policy=TEST_POLICY)

    created = {(cmd[1], cmd[2]) for cmd in dev.calls if cmd[0] == 'add'}
    recorded = [tuple(entry) for entry in seen[0]['temporary']]
    assert len(recorded) == len(set(recorded))
    assert created and created <= set(recorded)
    assert {row['name'] for row in summary['tested']} == {
        'actuator.mock', 'feedback.mock', 'controller.cascade_pid', 'bus.sim'}
    assert not record_path.exists()  # removed after a verified restore


def test_hard_kill_after_reboot_recovers_from_the_record(_isolated_bench_paths, monkeypatch) -> None:
    dev = FakeDevice(*_catalog_subset((0x70, 0x71, 0x20)), is_vdev=False)
    record_path = _isolated_bench_paths / 'layout-recovery.json'
    reboots = []

    def hook(command):
        if command[0] == 'reboot':
            reboots.append(command)
        # Fail cascade_pid's step 4, after its target and companions were saved.
        if command[0] == 'get' and dev._saved_instances.keys() - LOOPS_ONLY.keys() and any(
                key[0] == 0x20 for key in dev._saved_instances):
            raise RuntimeError('simulated hard kill')

    def killed(*_args, **_kwargs):  # the process dies before preserve_layout's cleanup
        raise KeyboardInterrupt

    real_restore = bench.layout.restore
    monkeypatch.setattr(bench.layout, 'restore', killed)
    dev.hook = hook
    with pytest.raises(RuntimeError, match='simulated hard kill'):
        conf.run_conformance_suite(dev, target='bench', mode='pinless', action_policy=TEST_POLICY)
    assert {key[0] for key in dev._saved_instances} >= {0x20, 0x70, 0x71}

    dev.hook = None
    real_restore(dev, Snapshot.from_json(json.loads(record_path.read_text(encoding='utf-8'))), message='')
    assert dev._saved_instances == LOOPS_ONLY


def test_unknown_type_after_companions_removes_them() -> None:
    dev = FakeDevice(*_catalog_subset((0x70, 0x71, 0x20)), is_vdev=True)
    dev.unregistered_types.add(0x20)

    with pytest.raises(conf.UnregisteredTypeError):
        conf.run_conformance_suite(dev, target='vdev', mode='all', action_policy=TEST_POLICY)
    removed = [cmd for cmd in dev.calls if cmd[0] == 'remove']
    assert len(removed) >= 2
    assert dev._pending_instances is None and dev._saved_instances == LOOPS_ONLY


def test_other_add_refusal_fails_and_restores() -> None:
    dev = FakeDevice(*_catalog_subset((0x70, 0x71, 0x20)), is_vdev=True)
    dev.add_refusals[0x20] = (5, 14)

    with pytest.raises(AssertionError, match='unexpected add refusal for controller.cascade_pid'):
        conf.run_conformance_suite(dev, target='vdev', mode='all', action_policy=TEST_POLICY)
    assert dev._pending_instances is None and dev._saved_instances == LOOPS_ONLY


def test_unexpected_action_failure_is_rejected() -> None:
    dev = FakeDevice(*_catalog_subset((0x70,)), is_vdev=True)
    dev.action_outcomes[(0x70, 768)] = (5, {'result': 9, 'detail': 0})  # Fault/None not allowed

    with pytest.raises(AssertionError, match='not in ACTION_POLICY'):
        conf.run_conformance_suite(dev, target='vdev', mode='all', action_policy=TEST_POLICY)


def test_bad_value_refusal_fails_unless_the_policy_lists_it() -> None:
    dev = FakeDevice(*_catalog_subset((0x70,)), is_vdev=True)
    dev.action_outcomes[(0x70, 768)] = (5, {'result': conf.RESULT_INVALID_ARGUMENT, 'detail': conf.DETAIL_BAD_VALUE})
    with pytest.raises(AssertionError, match='not in ACTION_POLICY'):
        conf.run_conformance_suite(dev, target='vdev', mode='all', action_policy=TEST_POLICY)

    dev = FakeDevice(*_catalog_subset((0x70,)), is_vdev=True)
    dev.action_outcomes[(0x70, 768)] = (5, {'result': conf.RESULT_INVALID_ARGUMENT, 'detail': conf.DETAIL_BAD_VALUE})
    policy = {('actuator.mock', 'ping'): conf.Run(frozenset({(conf.RESULT_INVALID_ARGUMENT, conf.DETAIL_BAD_VALUE)}))}
    summary = conf.run_conformance_suite(dev, target='vdev', mode='all', action_policy=policy)
    assert summary['tested'][0]['actions_executed'] == ['ping(refused:1/10)']


def test_unclassified_action_fails_before_any_change() -> None:
    dev = FakeDevice(*_catalog_subset((0x70, 0x71, 0x20)), is_vdev=True)
    with pytest.raises(AssertionError, match=r'actuator.mock.ping: classify it in ACTION_POLICY'):
        conf.run_conformance_suite(dev, target='vdev', mode='all', action_policy={
            ('controller.cascade_pid', 'reset_integrators'): conf.Run()})
    assert not [cmd for cmd in dev.calls if cmd[0] in ('add', 'set', 'save')]


def test_skip_policy_is_recorded_and_not_invoked() -> None:
    dev = FakeDevice(*_catalog_subset((0x70,)), is_vdev=True)
    summary = conf.run_conformance_suite(dev, target='vdev', mode='all', action_policy={
        ('actuator.mock', 'ping'): conf.Skip('drives the sensor')})
    row = summary['tested'][0]
    assert row['actions_executed'] == []
    assert row['actions_policy_skipped'] == {'ping': 'drives the sensor'}
    assert not [cmd for cmd in dev.calls if cmd[0] == 'action']


def test_aux_pin_guess_applies_only_to_link_types() -> None:
    dev = FakeDevice(*_catalog_subset((0x70, 0x42, 0x48, 0x24)), is_vdev=True)
    staged = []

    def hook(command):
        if command[0] == 'set':
            staged.extend(command[1:])

    dev.hook = hook
    summary = conf.run_conformance_suite(dev, target='vdev', mode='all', action_policy=TEST_POLICY)
    rows = {row['name']: row for row in summary['tested']}
    assert rows['actuator.mock']['params_default_only'] == ['channel']
    assert rows['actuator.aux_pwm_dir']['params_default_only'] == []
    assert not [expr for expr in staged if expr.startswith('112:') and expr.split('=')[0].endswith(':5')
                and expr.split('=')[1] != '255']
    aux_pins = [expr for expr in staged if expr.startswith('36:') and expr.split(':')[2].split('=')[0] in ('1', '2')]
    assert any(expr.endswith('=1') for expr in aux_pins) and any(expr.endswith('=2') for expr in aux_pins)


def test_gpio_test_defers_when_any_type_lacks_pins(monkeypatch) -> None:
    from hil import test_conformance

    dev = FakeDevice(*_catalog_subset((0x70, 0x21, 0x30)), is_vdev=False)
    monkeypatch.setattr(test_conformance, 'Device', lambda *_args: dev)
    monkeypatch.setattr(test_conformance, 'MODULE_CATALOG', {'actuator.pwm_dir', 'imu.bno055', 'bus.sim'})
    monkeypatch.setattr(conf, 'ACTION_POLICY', TEST_POLICY)
    written = {}
    monkeypatch.setattr(test_conformance, 'write_json', lambda path, data: written.setdefault(path, data))

    class Deferred(Exception):
        pass

    def defer(reason):
        raise Deferred(reason)

    evidence = SimpleNamespace(path=lambda name: name, metric=lambda *_args: None, defer=defer)
    bench_env = SimpleNamespace(protocol_port='COM99', cli_path='fake-cli',
                                inventory=SimpleNamespace(pool_pins=lambda _eligible: (39, 40, 41)))
    # imu.bno055 is excluded on bench; pwm_dir (2 pins) runs; a 4-pin type would not.
    items = dev._items
    items[0x21] = [*items[0x21], *(
        _item(i, f'pin_{i}', conf.TYPE_U8,
                                  flags=conf.FLAG_REBOOT | conf.FLAG_PERSIST | conf.FLAG_GPIO, default_bits=255)
        for i in (3, 4))]
    with pytest.raises(Deferred, match=r'actuator.pwm_dir \(needs 4\)'):
        test_conformance.test_conformance_gpio(bench_env, evidence)
    assert written['conformance_gpio.json']['skipped_insufficient_pins'] == {
        'actuator.pwm_dir': {'required': 4, 'available': 3}}
