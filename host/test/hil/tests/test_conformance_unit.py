"""Offline unit tests for descriptor-driven conformance (host/test/hil/_conformance.py)."""
from __future__ import annotations

from dataclasses import dataclass
import json
from types import SimpleNamespace

import pytest

from bench.cli import CliError
from hil import _conformance as conf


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


@dataclass
class _FakeResult:
    returncode: int
    stdout: str
    stderr: str = ''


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

    def _run(self, command, timeout):
        self.calls.append(tuple(command))
        if command[0] == 'action':
            tid, inst, act_id = self._parse_ref(command[1])
            code, payload = self.action_outcomes.get((tid, act_id), (0, {'values': [0], 'blob_hex': ''}))
            if code == 0:
                it = self._item_map(tid)[act_id]
                tv = payload.get('typed_values')
                if tv is None:
                    tv = [0] * len(it.get('results', []))
                env = {'ok': True, 'data': {'values': payload.get('values', []), 'blob_hex': '', 'typed_values': tv}}
            else:
                env = {'ok': False, 'error': 'rejected', 'exit_code': 5, 'result': payload['result'], 'detail': payload['detail']}
            return _FakeResult(code, json.dumps(env))
        if command[0] == 'add':
            tid = int(command[1])
            if tid in self.unregistered_types:
                env = {'ok': False, 'error': 'unknown type', 'exit_code': 5, 'result': 1, 'detail': conf.DETAIL_UNKNOWN_TYPE}
                return _FakeResult(5, json.dumps(env))
            res = self(*command)
            return _FakeResult(0, json.dumps({'ok': True, 'data': res}))
        raise AssertionError(f'unexpected _run command: {command}')

    def _envelope(self, command, result, output, accepted):
        env = json.loads(output)
        assert result.returncode in accepted
        return env

    def __call__(self, *command, code=0, timeout=None):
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
            return self('info')
        if cmd in ('disarm', 'discard'):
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


def test_vdev_conformance_covers_all_types_chunks_batches_and_recursive_companions() -> None:
    types, items, enums = _sample_catalog()
    dev = FakeDevice(types, items, enums, is_vdev=True)
    dev.action_outcomes[(0x20, 768)] = (5, {'result': conf.RESULT_NOT_ARMED, 'detail': conf.DETAIL_WRONG_STATE})

    summary = conf.run_conformance_suite(dev, target='vdev', mode='all')
    tested_names = {row['name']: row for row in summary['tested']}

    assert summary['excluded'] == {}
    assert set(tested_names) == {
        'actuator.mock', 'feedback.mock', 'controller.cascade_pid',
        'actuator.pwm_dir', 'imu.bno055', 'bus.sim', 'link.aux',
        'actuator.aux_pwm_dir', 'fusion.mock',
    }
    assert tested_names['actuator.mock']['actions_executed'] == ['ping(ok)']
    assert tested_names['actuator.mock']['actions_skipped'] == ['drive', 'blob_act']
    assert tested_names['controller.cascade_pid']['actions_executed'] == ['reset_integrators(refused:7/46)']
    assert len(tested_names['controller.cascade_pid']['companions']) == 2
    assert len(tested_names['actuator.aux_pwm_dir']['companions']) == 2  # bus.sim + link.aux
    assert dev._saved_instances == {
        (5, 0): {'type': 5, 'instance': 0, 'loop': 255, 'state': 0, 'label': 'fast'},
        (5, 1): {'type': 5, 'instance': 1, 'loop': 255, 'state': 0, 'label': 'slow'},
    }


def test_bench_pinless_and_gpio_modes_respect_exclusions_and_pin_budget() -> None:
    types, items, enums = _sample_catalog()
    dev = FakeDevice(types, items, enums, is_vdev=False)

    pinless = conf.run_conformance_suite(dev, target='bench', mode='pinless')
    pinless_names = {row['name'] for row in pinless['tested']}
    assert pinless_names == {'actuator.mock', 'feedback.mock', 'controller.cascade_pid', 'bus.sim', 'fusion.mock'}
    assert 'imu.bno055' in pinless['excluded']
    assert 'link.aux' in pinless['excluded']
    assert 'actuator.aux_pwm_dir' in pinless['excluded']
    assert 'actuator.pwm_dir' not in pinless_names

    gpio_too_few = conf.run_conformance_suite(dev, target='bench', mode='gpio', pins=(39,))
    assert gpio_too_few['tested'] == []
    assert gpio_too_few['skipped_insufficient_pins'] == {'actuator.pwm_dir': {'required': 2, 'available': 1}}

    gpio_ok = conf.run_conformance_suite(dev, target='bench', mode='gpio', pins=(39, 40))
    assert [row['name'] for row in gpio_ok['tested']] == ['actuator.pwm_dir']


def test_unregistered_ktype_table_entry_is_recorded_and_skipped() -> None:
    types, items, enums = _sample_catalog()
    dev = FakeDevice([t for t in types if t['type'] in (0, 5, 0x70, 0x42)], items, enums, is_vdev=False)
    dev.unregistered_types.add(0x42)  # bus.sim not registered on physical firmware

    summary = conf.run_conformance_suite(dev, target='bench', mode='pinless')
    assert [row['name'] for row in summary['tested']] == ['actuator.mock']
    assert 'bus.sim' in summary['unregistered']


def test_unexpected_action_failure_is_rejected() -> None:
    types, items, enums = _sample_catalog()
    dev = FakeDevice([t for t in types if t['type'] in (0, 5, 0x70)], items, enums, is_vdev=True)
    dev.action_outcomes[(0x70, 768)] = (5, {'result': 9, 'detail': 0})  # Fault/None not allowed

    with pytest.raises(AssertionError, match='unexpected action refusal'):
        conf.run_conformance_suite(dev, target='vdev', mode='all')
