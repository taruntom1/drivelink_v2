"""Descriptor-driven module conformance suite for DriveLink vdev and bench."""
from __future__ import annotations

from dataclasses import dataclass, field
import struct
import time
from typing import Iterable

from bench import preflight, preserve_layout
from bench.cli import retryable_rejection
from bench.inventory import RESERVED_GPIOS
from bench.layout import layout_keys

BUILTIN_TYPES = frozenset({0, 5})  # system (0x00), loop (0x05)

KIND_PARAM = 0
KIND_ACTION = 3

TYPE_BOOL = 0
TYPE_U8 = 1
TYPE_U16 = 2
TYPE_U32 = 3
TYPE_I32 = 4
TYPE_F32 = 5
TYPE_ENUM = 6

FLAG_REBOOT = 0x01
FLAG_PERSIST = 0x02
FLAG_READ_ONLY = 0x04
FLAG_GPIO = 0x20
FLAG_SOURCE = 0x80

BLOB_NONE = 0

MAX_BATCH_REFS = 64

RESERVED_TEST_GPIO = 19  # USB D- on ESP32-S3; policy always refuses with GpioNotAllowed
INVALID_WIRING_REF = 0x00FF
INVALID_SOURCE_REF = 0xFF000001

RESULT_INVALID_ARGUMENT = 1
RESULT_BUSY = 5
RESULT_NOT_ARMED = 7
DETAIL_UNKNOWN_TYPE = 2
DETAIL_READ_ONLY = 7
DETAIL_GPIO_NOT_ALLOWED = 24
DETAIL_BAD_REF = 25
DETAIL_BAD_VALUE = 10
DETAIL_WRONG_STATE = 46

ALLOWED_ACTION_REFUSALS = frozenset({
    (RESULT_BUSY, DETAIL_WRONG_STATE),
    (RESULT_NOT_ARMED, DETAIL_WRONG_STATE),
    (RESULT_INVALID_ARGUMENT, DETAIL_BAD_VALUE),
})

CONFORMANCE_ELIGIBLE_GPIOS = tuple(pin for pin in range(49) if pin not in RESERVED_GPIOS)
VDEV_SYNTHETIC_GPIOS = (1, 2, 4, 5, 6, 7, 8, 9)
REQUIRED_GPIO_OVERRIDES = {'bus.spi': 3, 'bus.i2c': 2, 'link.aux': 0}

BENCH_EXCLUSIONS: dict[str, str] = {
    'imu.bno055': (
        'requires a physical BNO055 sensor on I2C (start() fails InitFailed without hardware; '
        'missing-sensor path covered by test_imu_missing_sensor, full IMU in Phase D2)'
    ),
    'link.aux': 'requires an aux bus peer (aux-pair / Phase E); covered on vdev via bus.sim',
    'actuator.aux_pwm_dir': 'requires a link.aux peer on an aux bus (aux-pair); covered on vdev via bus.sim',
    'feedback.aux_quadrature': 'requires a link.aux peer on an aux bus (aux-pair); covered on vdev via bus.sim',
    'actuator.aux_servo_pwm': 'requires a link.aux peer on an aux bus (aux-pair); covered on vdev via bus.sim',
    'controller.aux_cascade_pid': 'requires a link.aux peer on an aux bus (aux-pair); covered on vdev via bus.sim',
}

_INT_MAX = {
    TYPE_U8: 0xFF,
    TYPE_U16: 0xFFFF,
    TYPE_U32: 0xFFFFFFFF,
    TYPE_I32: 0x7FFFFFFF,
}
_INT_MIN = {
    TYPE_U8: 0,
    TYPE_U16: 0,
    TYPE_U32: 0,
    TYPE_I32: -0x80000000,
}


class UnregisteredTypeError(RuntimeError):
    """Raised when a descriptor type from kTypeTable is not registered on the target."""


@dataclass
class CreatedInstance:
    type_id: int
    instance: int
    label: str
    loop_id: int


@dataclass
class TypeConformanceResult:
    type_id: int
    name: str
    loop_id: int
    params_checked: int
    live_params_checked: int
    actions_executed: list[str] = field(default_factory=list)
    actions_skipped: list[str] = field(default_factory=list)
    companions: list[str] = field(default_factory=list)

    def to_dict(self) -> dict[str, object]:
        return {
            'type_id': self.type_id,
            'name': self.name,
            'loop_id': self.loop_id,
            'params_checked': self.params_checked,
            'live_params_checked': self.live_params_checked,
            'actions_executed': self.actions_executed,
            'actions_skipped': self.actions_skipped,
            'companions': self.companions,
        }


def decode_bits(value_type: int, bits: int) -> bool | int | float:
    """Decode raw 32-bit wire slot bits according to ValueType."""
    masked = bits & 0xFFFFFFFF
    if value_type == TYPE_BOOL:
        return bool(masked)
    if value_type in (TYPE_U8, TYPE_U16, TYPE_U32, TYPE_ENUM):
        return masked
    if value_type == TYPE_I32:
        return struct.unpack('<i', struct.pack('<I', masked))[0]
    if value_type == TYPE_F32:
        return struct.unpack('<f', struct.pack('<I', masked))[0]
    raise ValueError(f'unsupported value_type {value_type!r}')


def encode_bits(value_type: int, value: bool | int | float) -> int:
    """Encode a Python scalar value into raw 32-bit wire slot bits."""
    if value_type == TYPE_BOOL:
        return 1 if value else 0
    if value_type in (TYPE_U8, TYPE_U16, TYPE_U32, TYPE_ENUM):
        return int(value) & 0xFFFFFFFF
    if value_type == TYPE_I32:
        return struct.unpack('<I', struct.pack('<i', int(value)))[0]
    if value_type == TYPE_F32:
        return struct.unpack('<I', struct.pack('<f', float(value)))[0]
    raise ValueError(f'unsupported value_type {value_type!r}')


def format_cli_value(value_type: int, bits: int) -> str:
    """Format raw 32-bit slot bits as a CLI parameter argument string."""
    if value_type == TYPE_BOOL:
        return 'true' if (bits & 0xFFFFFFFF) else 'false'
    if value_type in (TYPE_U8, TYPE_U16, TYPE_U32, TYPE_ENUM):
        return str(bits & 0xFFFFFFFF)
    if value_type == TYPE_I32:
        return str(decode_bits(TYPE_I32, bits))
    if value_type == TYPE_F32:
        value = decode_bits(TYPE_F32, bits)
        return f'{value:.9g}'
    raise ValueError(f'unsupported value_type {value_type!r}')


def out_of_bounds_cli_values(item: dict) -> tuple[str | None, str | None]:
    """Return (below_min, above_max) CLI strings representable within the scalar type."""
    vtype = item['value_type']
    if vtype not in (TYPE_U8, TYPE_U16, TYPE_U32, TYPE_I32, TYPE_F32):
        return None, None
    below: str | None = None
    above: str | None = None
    if vtype == TYPE_F32:
        if item.get('has_min'):
            min_val = float(decode_bits(TYPE_F32, item['min_bits']))
            cand = min_val - max(1.0, abs(min_val) * 0.1)
            below = f'{cand:.9g}'
        if item.get('has_max'):
            max_val = float(decode_bits(TYPE_F32, item['max_bits']))
            cand = max_val + max(1.0, abs(max_val) * 0.1)
            above = f'{cand:.9g}'
        return below, above

    if item.get('has_min'):
        min_val = int(decode_bits(vtype, item['min_bits']))
        if min_val > _INT_MIN[vtype]:
            below = str(min_val - 1)
    if item.get('has_max'):
        max_val = int(decode_bits(vtype, item['max_bits']))
        if max_val < _INT_MAX[vtype]:
            above = str(max_val + 1)
    return below, above


def gpio_params(items: Iterable[dict]) -> list[dict]:
    return [it for it in items if it['kind'] == KIND_PARAM and (it['flags'] & FLAG_GPIO)]


def required_gpio_count(type_name: str, items: Iterable[dict]) -> int:
    gpios = gpio_params(items)
    return REQUIRED_GPIO_OVERRIDES.get(type_name, len(gpios))


def select_loop(loops: list[dict], loop_mask: int) -> dict:
    """Pick a compatible loop from info['loops'], preferring realtime when both match."""
    candidates = []
    for lp in loops:
        bit = 1 if lp.get('realtime') else 2
        if loop_mask & bit:
            candidates.append(lp)
    if not candidates:
        raise RuntimeError(f'no loop matches loop_mask={loop_mask:#x}: {loops}')
    candidates.sort(key=lambda lp: (0 if lp.get('realtime') else 1, lp['id']))
    return candidates[0]


def _pick_f32_persisted(item: dict) -> int:
    min_val = float(decode_bits(TYPE_F32, item['min_bits']))
    max_val = float(decode_bits(TYPE_F32, item['max_bits']))
    default_bits = item['default_bits'] & 0xFFFFFFFF
    default_val = float(decode_bits(TYPE_F32, default_bits))
    span = max_val - min_val
    if span <= 0.0:
        return default_bits
    delta = min(span * 0.1, 0.25)
    name = item['name']
    # Coupled servo bounds: keep min_angle <= limit_min <= limit_max <= max_angle.
    if name == 'limit_min':
        orders = (default_val + delta, default_val - delta)
    elif name == 'limit_max':
        orders = (default_val - delta, default_val + delta)
    elif name.startswith('min_'):
        orders = (default_val - delta, default_val + delta)
    elif name.startswith('max_'):
        orders = (default_val + delta, default_val - delta)
    else:
        orders = (default_val + delta, default_val - delta)

    for cand in (*orders, min_val + span * 0.5, min_val, max_val):
        if min_val <= cand <= max_val:
            bits = encode_bits(TYPE_F32, cand)
            if bits != default_bits:
                return bits
    return default_bits


def _pick_int_persisted(item: dict) -> int:
    vtype = item['value_type']
    min_val = int(decode_bits(vtype, item['min_bits']))
    max_val = int(decode_bits(vtype, item['max_bits']))
    default_bits = item['default_bits'] & 0xFFFFFFFF
    default_val = int(decode_bits(vtype, default_bits))
    if min_val >= max_val:
        return default_bits
    name = item['name']
    if name.startswith('min_') or name == 'limit_min':
        orders = (default_val - 1, default_val + 1)
    elif name.startswith('max_') or name == 'limit_max':
        orders = (default_val + 1, default_val - 1)
    else:
        orders = (default_val + 1, default_val - 1)
    for cand in (*orders, min_val, max_val):
        if min_val <= cand <= max_val:
            bits = encode_bits(vtype, cand)
            if bits != default_bits:
                return bits
    return default_bits


def choose_persisted_bits(
    item: dict,
    *,
    enums: list[dict],
    pin_iter,
    aux_pin_iter,
    companion_ref: int | None,
) -> int:
    """Choose a valid, preferably non-default raw 32-bit value for persistence testing."""
    flags = item['flags']
    vtype = item['value_type']
    default_bits = item['default_bits'] & 0xFFFFFFFF

    if flags & FLAG_GPIO:
        return next(pin_iter, 255)
    if item.get('ref'):
        return companion_ref if companion_ref is not None else 0
    if flags & FLAG_SOURCE:
        return 0
    if vtype == TYPE_BOOL:
        return 0 if default_bits else 1
    if vtype == TYPE_ENUM:
        for entry in enums:
            if entry['value'] != default_bits:
                return entry['value']
        return default_bits
    if vtype == TYPE_U8 and not item.get('has_min') and not item.get('has_max') and default_bits == 255:
        return next(aux_pin_iter)
    if item.get('has_min') and item.get('has_max'):
        if vtype == TYPE_F32:
            return _pick_f32_persisted(item)
        return _pick_int_persisted(item)
    if vtype == TYPE_F32:
        cand = 1.0 if decode_bits(TYPE_F32, default_bits) == 0.0 else 0.0
        return encode_bits(TYPE_F32, cand)
    if vtype == TYPE_U8:
        return 1 if default_bits == 0 else (default_bits - 1) & 0xFF
    return 1 if default_bits == 0 else 0


def chunked_set(cli, assignments: list[tuple[str, str]]) -> list[int]:
    """Execute batched `set` calls of at most MAX_BATCH_REFS entries and return applied bits."""
    applied: list[int] = []
    for start in range(0, len(assignments), MAX_BATCH_REFS):
        chunk = assignments[start:start + MAX_BATCH_REFS]
        if not chunk:
            continue
        res = cli('set', *(f'{ref}={val}' for ref, val in chunk))
        applied.extend(res['values'])
    return applied


def chunked_get(cli, refs: list[str], *, pending: bool = False) -> list[int]:
    """Execute batched `get` or `get-pending` calls of at most MAX_BATCH_REFS refs."""
    cmd = 'get-pending' if pending else 'get'
    values: list[int] = []
    for start in range(0, len(refs), MAX_BATCH_REFS):
        chunk = refs[start:start + MAX_BATCH_REFS]
        if not chunk:
            continue
        res = cli(cmd, *chunk)
        values.extend(res['values'])
    return values


def _run_action_checked(cli, ref: str, expected_results: int) -> tuple[str, int | None]:
    """Invoke a 0-arg, no-blob action and accept Ok or documented safe refusals."""
    command = ('action', ref)
    for attempt in range(10):
        raw = cli._run(command, None)
        envelope = cli._envelope(command, raw, raw.stdout, (0, 5))
        if raw.returncode == 0:
            data = envelope.get('data', envelope)
            assert len(data.get('typed_values', [])) == expected_results, (ref, data)
            return 'ok', None
        if retryable_rejection(command, envelope) and attempt < 9:
            time.sleep(0.02)
            continue
        pair = (envelope.get('result'), envelope.get('detail'))
        assert pair in ALLOWED_ACTION_REFUSALS, f'{ref}: unexpected action refusal {envelope!r}'
        return f'refused:{pair[0]}/{pair[1]}', pair[0]
    raise AssertionError(f'{ref}: exhausted retries')


def _pick_companion_type(
    category: str,
    exclude_type: int,
    loop_realtime: bool,
    types_by_id: dict[int, dict],
    items_by_type: dict[int, list[dict]],
    *,
    target: str,
) -> dict:
    loop_bit = 1 if loop_realtime else 2
    candidates = []
    for t in types_by_id.values():
        if t['type'] == exclude_type or not t['name'].startswith(category + '.'):
            continue
        if not (t['loop_mask'] & loop_bit):
            continue
        if target == 'bench' and t['name'] in BENCH_EXCLUSIONS:
            continue
        if gpio_params(items_by_type[t['type']]):
            continue
        candidates.append(t)
    if not candidates:
        # On vdev, link.aux has an optional nrst GPIO (255=unset), so allow it as a companion.
        for t in types_by_id.values():
            if t['type'] == exclude_type or not t['name'].startswith(category + '.'):
                continue
            if not (t['loop_mask'] & loop_bit):
                continue
            if target == 'bench' and t['name'] in BENCH_EXCLUSIONS:
                continue
            candidates.append(t)
    if not candidates:
        raise RuntimeError(f'no compatible companion type for ref category {category!r} (target={target})')
    candidates.sort(
        key=lambda t: (
            0 if (t['name'].endswith('.mock') or t['name'] == 'bus.sim') else 1,
            len(gpio_params(items_by_type[t['type']])),
            t['type'],
        )
    )
    return candidates[0]


def provision_companions(
    cli,
    target_type: dict,
    loop_id: int,
    loop_realtime: bool,
    types_by_id: dict[int, dict],
    items_by_type: dict[int, list[dict]],
    *,
    target: str,
    created: list[CreatedInstance],
    counter: list[int],
    is_root: bool = True,
) -> dict[int, int]:
    """Recursively add and minimally configure companion instances for `ref` params.

    Returns a map of item_id -> packed wiring ref ((comp_type << 8) | comp_inst).
    """
    if not is_root and target_type['name'] == 'feedback.mock':
        return {}

    refs: dict[int, int] = {}
    items = items_by_type[target_type['type']]
    for item in items:
        if item['kind'] != KIND_PARAM or not item.get('ref'):
            continue
        comp_type = _pick_companion_type(
            item['ref'],
            target_type['type'],
            loop_realtime,
            types_by_id,
            items_by_type,
            target=target,
        )
        comp_refs = provision_companions(
            cli,
            comp_type,
            loop_id,
            loop_realtime,
            types_by_id,
            items_by_type,
            target=target,
            created=created,
            counter=counter,
            is_root=False,
        )
        counter[0] += 1
        label = f'conf_dep_{counter[0]}'
        inst = cli('add', comp_type['type'], label, loop_id)['instance']
        created.append(CreatedInstance(comp_type['type'], inst, label, loop_id))

        assignments: list[tuple[str, str]] = []
        aux_pins = iter(range(1, 18))
        for citem in items_by_type[comp_type['type']]:
            if citem['kind'] != KIND_PARAM:
                continue
            cref = f"{comp_type['type']}:{inst}:{citem['id']}"
            if citem['id'] in comp_refs:
                assignments.append((cref, str(comp_refs[citem['id']])))
            elif (
                citem['value_type'] == TYPE_U8
                and not citem.get('has_min')
                and not citem.get('has_max')
                and (citem['default_bits'] & 0xFFFFFFFF) == 255
                and not (citem['flags'] & FLAG_GPIO)
            ):
                assignments.append((cref, str(next(aux_pins))))
        if assignments:
            chunked_set(cli, assignments)
        refs[item['id']] = (comp_type['type'] << 8) | inst
    return refs


def _assert_sweep(cli, type_id: int, inst: int, params: list[dict], enums_map: dict[int, list[dict]]) -> None:
    """Run batched min/below-min-clamp/max/above-max-clamp/bool/enum writes on `params`."""
    sweepable = [
        p for p in params
        if not (p['flags'] & (FLAG_READ_ONLY | FLAG_GPIO | FLAG_SOURCE)) and not p.get('ref')
    ]
    if not sweepable:
        return

    # 1. Default values
    defaults = [(f"{type_id}:{inst}:{p['id']}", format_cli_value(p['value_type'], p['default_bits'])) for p in sweepable]
    got = chunked_set(cli, defaults)
    for p, actual in zip(sweepable, got):
        assert actual == (p['default_bits'] & 0xFFFFFFFF), (type_id, p['name'], actual, p['default_bits'])

    # 2. Min and below-min clamping
    min_params = [p for p in sweepable if p.get('has_min')]
    if min_params:
        got = chunked_set(cli, [(f"{type_id}:{inst}:{p['id']}", format_cli_value(p['value_type'], p['min_bits'])) for p in min_params])
        for p, actual in zip(min_params, got):
            assert actual == (p['min_bits'] & 0xFFFFFFFF), (type_id, p['name'], 'min', actual, p['min_bits'])

        below_pairs = []
        for p in min_params:
            below_text, _ = out_of_bounds_cli_values(p)
            if below_text is not None:
                below_pairs.append((p, below_text))
        if below_pairs:
            got = chunked_set(cli, [(f"{type_id}:{inst}:{p['id']}", txt) for p, txt in below_pairs])
            for (p, _), actual in zip(below_pairs, got):
                assert actual == (p['min_bits'] & 0xFFFFFFFF), (type_id, p['name'], 'below_min clamp', actual, p['min_bits'])

    # 3. Max and above-max clamping
    max_params = [p for p in sweepable if p.get('has_max')]
    if max_params:
        got = chunked_set(cli, [(f"{type_id}:{inst}:{p['id']}", format_cli_value(p['value_type'], p['max_bits'])) for p in max_params])
        for p, actual in zip(max_params, got):
            assert actual == (p['max_bits'] & 0xFFFFFFFF), (type_id, p['name'], 'max', actual, p['max_bits'])

        above_pairs = []
        for p in max_params:
            _, above_text = out_of_bounds_cli_values(p)
            if above_text is not None:
                above_pairs.append((p, above_text))
        if above_pairs:
            got = chunked_set(cli, [(f"{type_id}:{inst}:{p['id']}", txt) for p, txt in above_pairs])
            for (p, _), actual in zip(above_pairs, got):
                assert actual == (p['max_bits'] & 0xFFFFFFFF), (type_id, p['name'], 'above_max clamp', actual, p['max_bits'])

    # 4. Bool toggle
    bool_params = [p for p in sweepable if p['value_type'] == TYPE_BOOL]
    if bool_params:
        for val_str, expected_bit in (('false', 0), ('true', 1)):
            got = chunked_set(cli, [(f"{type_id}:{inst}:{p['id']}", val_str) for p in bool_params])
            for p, actual in zip(bool_params, got):
                assert actual == expected_bit, (type_id, p['name'], val_str, actual)

    # 5. Enum values + CLI unlisted rejection
    for p in sweepable:
        if p['value_type'] != TYPE_ENUM:
            continue
        pref = f"{type_id}:{inst}:{p['id']}"
        for entry in enums_map[p['id']]:
            got = cli('set', f"{pref}={entry['name']}")['values'][0]
            assert got == entry['value'], (type_id, p['name'], entry, got)
        cli('set', f'{pref}=__invalid_enum__', code=2)


def run_type_conformance(
    cli,
    target_type: dict,
    *,
    loops: list[dict],
    types_by_id: dict[int, dict],
    items_by_type: dict[int, list[dict]],
    enums_by_type: dict[int, dict[int, list[dict]]],
    baseline_keys: set[tuple[int, int, int, str]],
    temporary: list[tuple[int, str]],
    target: str,
    pins: tuple[int, ...],
) -> TypeConformanceResult:
    """Run the 6-step descriptor conformance flow for one module type."""
    type_id = target_type['type']
    items = items_by_type[type_id]
    enums_map = enums_by_type[type_id]
    params = [it for it in items if it['kind'] == KIND_PARAM]
    actions = [it for it in items if it['kind'] == KIND_ACTION]

    loop = select_loop(loops, target_type['loop_mask'])
    loop_id = loop['id']
    loop_realtime = bool(loop.get('realtime'))

    created: list[CreatedInstance] = []
    companion_refs = provision_companions(
        cli,
        target_type,
        loop_id,
        loop_realtime,
        types_by_id,
        items_by_type,
        target=target,
        created=created,
        counter=[0],
        is_root=True,
    )
    target_label = f'conf_{type_id}'
    raw_add = cli._run(('add', type_id, target_label, loop_id), None)
    add_env = cli._envelope(('add', type_id, target_label, loop_id), raw_add, raw_add.stdout, (0, 5))
    if raw_add.returncode == 5:
        if add_env.get('detail') == DETAIL_UNKNOWN_TYPE:
            for item_created in reversed(created):
                cli('remove', item_created.type_id, item_created.instance)
            if created:
                cli('discard')
            temporary.clear()
            raise UnregisteredTypeError(target_type['name'])
        raise AssertionError(f"unexpected add refusal for {target_type['name']}: {add_env!r}")
    inst = add_env.get('data', add_env)['instance']
    created.append(CreatedInstance(type_id, inst, target_label, loop_id))

    temporary.clear()
    temporary.extend((c.type_id, c.label) for c in created)

    # 1. Verify initial pending defaults.
    all_param_refs = [f"{type_id}:{inst}:{p['id']}" for p in params]
    if all_param_refs:
        initial_vals = chunked_get(cli, all_param_refs, pending=True)
        for p, actual in zip(params, initial_vals):
            assert actual == (p['default_bits'] & 0xFFFFFFFF), (
                target_type['name'], p['name'], 'initial default', actual, p['default_bits']
            )

    # 2. Pending sweep + wire refusals.
    for p in params:
        if p['flags'] & FLAG_READ_ONLY:
            err = cli('set', f"{type_id}:{inst}:{p['id']}={format_cli_value(p['value_type'], p['default_bits'])}", code=5)
            assert (err.get('result'), err.get('detail')) == (RESULT_INVALID_ARGUMENT, DETAIL_READ_ONLY), err

    writable = [p for p in params if not (p['flags'] & FLAG_READ_ONLY)]
    _assert_sweep(cli, type_id, inst, writable, enums_map)

    gpio_checked = ref_checked = source_checked = False
    for p in writable:
        pref = f"{type_id}:{inst}:{p['id']}"
        if (p['flags'] & FLAG_GPIO) and not gpio_checked:
            err = cli('set', f'{pref}={RESERVED_TEST_GPIO}', code=5)
            assert (err.get('result'), err.get('detail')) == (RESULT_INVALID_ARGUMENT, DETAIL_GPIO_NOT_ALLOWED), err
            gpio_checked = True
        if p.get('ref') and not ref_checked:
            err = cli('set', f'{pref}={INVALID_WIRING_REF}', code=5)
            assert (err.get('result'), err.get('detail')) == (RESULT_INVALID_ARGUMENT, DETAIL_BAD_REF), err
            ref_checked = True
        if (p['flags'] & FLAG_SOURCE) and not source_checked:
            err = cli('set', f'{pref}={INVALID_SOURCE_REF}', code=5)
            assert (err.get('result'), err.get('detail')) == (RESULT_INVALID_ARGUMENT, DETAIL_BAD_REF), err
            source_checked = True

    # Stage final persisted non-default configuration.
    pin_iter = iter(pins)
    aux_pin_iter = iter(range(1, 18))
    expected_bits: dict[int, int] = {}
    stage_pairs: list[tuple[str, str]] = []
    for p in writable:
        chosen = choose_persisted_bits(
            p,
            enums=enums_map.get(p['id'], []),
            pin_iter=pin_iter,
            aux_pin_iter=aux_pin_iter,
            companion_ref=companion_refs.get(p['id']),
        )
        expected_bits[p['id']] = chosen
        stage_pairs.append((f"{type_id}:{inst}:{p['id']}", format_cli_value(p['value_type'], chosen)))
    if stage_pairs:
        chunked_set(cli, stage_pairs)

    # 3. Save and reboot; verify every created instance is running (state == 0).
    cli.reboot(save=True)
    active = {(row['type'], row['instance']): row for row in cli('instances')}
    for item_created in created:
        row = active.get((item_created.type_id, item_created.instance))
        assert row is not None and row['state'] == 0, (target_type['name'], item_created, row)

    # 4. Read back persisted values and run live-param sweep.
    if all_param_refs:
        after_boot = chunked_get(cli, all_param_refs, pending=False)
        for p, actual in zip(params, after_boot):
            if p['flags'] & FLAG_READ_ONLY:
                continue
            expected = expected_bits[p['id']] if (p['flags'] & FLAG_PERSIST) else (p['default_bits'] & 0xFFFFFFFF)
            assert actual == expected, (target_type['name'], p['name'], 'post-reboot readback', actual, expected)

    live_params = [p for p in writable if not (p['flags'] & FLAG_REBOOT)]
    if live_params:
        _assert_sweep(cli, type_id, inst, live_params, enums_map)
        restore_live = [
            (f"{type_id}:{inst}:{p['id']}", format_cli_value(p['value_type'], expected_bits[p['id']]))
            for p in live_params
        ]
        chunked_set(cli, restore_live)
        verified_live = chunked_get(cli, [ref for ref, _ in restore_live], pending=False)
        for p, actual in zip(live_params, verified_live):
            assert actual == expected_bits[p['id']], (target_type['name'], p['name'], 'live restore', actual)

    # 5. Execute 0-arg, no-blob actions.
    executed: list[str] = []
    skipped: list[str] = []
    for act in actions:
        if act.get('args') or act.get('blob_direction', BLOB_NONE) != BLOB_NONE:
            skipped.append(act['name'])
            continue
        outcome, _ = _run_action_checked(cli, f"{type_id}:{inst}:{act['id']}", len(act.get('results', [])))
        executed.append(f"{act['name']}({outcome})")

    # 6. Remove target and companions in reverse order, save/reboot, verify baseline layout.
    for item_created in reversed(created):
        cli('remove', item_created.type_id, item_created.instance)
    cli.reboot(save=True)
    assert layout_keys(cli('instances')) == baseline_keys, (target_type['name'], 'layout not restored')
    temporary.clear()

    return TypeConformanceResult(
        type_id=type_id,
        name=target_type['name'],
        loop_id=loop_id,
        params_checked=len(writable),
        live_params_checked=len(live_params),
        actions_executed=executed,
        actions_skipped=skipped,
        companions=[c.label for c in created[:-1]],
    )


def run_conformance_suite(
    cli,
    *,
    target: str,
    mode: str = 'all',
    pins: Iterable[int] = (),
) -> dict[str, object]:
    """Discover registered module types and run descriptor conformance on `target`."""
    if mode not in ('all', 'pinless', 'gpio'):
        raise ValueError(f'invalid conformance mode: {mode!r}')

    info, snapshot = preflight(cli)
    baseline_keys = layout_keys(snapshot.instances)
    pin_tuple = tuple(pins) if target == 'bench' else VDEV_SYNTHETIC_GPIOS

    tested: list[dict[str, object]] = []
    excluded: dict[str, str] = {}
    unregistered: dict[str, str] = {}
    skipped_pins: dict[str, dict[str, int]] = {}

    with preserve_layout(cli, info, snapshot, message=''):
        types_raw = cli('types')
        hostable = [t for t in types_raw if t['type'] not in BUILTIN_TYPES and t['loop_mask'] != 0]
        types_by_id = {t['type']: t for t in hostable}
        items_by_type = {t['type']: cli('items', t['type']) for t in hostable}
        enums_by_type: dict[int, dict[int, list[dict]]] = {}
        for t in hostable:
            tid = t['type']
            enums_by_type[tid] = {
                it['id']: cli('enums', tid, it['id'])
                for it in items_by_type[tid]
                if it['kind'] == KIND_PARAM and it['value_type'] == TYPE_ENUM
            }

        selected: list[dict] = []
        for t in sorted(hostable, key=lambda entry: entry['type']):
            name = t['name']
            if target == 'bench' and name in BENCH_EXCLUSIONS:
                excluded[name] = BENCH_EXCLUSIONS[name]
                continue
            gpios = gpio_params(items_by_type[t['type']])
            if mode == 'pinless' and gpios:
                continue
            if mode == 'gpio':
                if not gpios:
                    continue
                needed = required_gpio_count(name, items_by_type[t['type']])
                if needed > len(pin_tuple):
                    skipped_pins[name] = {'required': needed, 'available': len(pin_tuple)}
                    continue
            selected.append(t)

        for t in selected:
            try:
                result = run_type_conformance(
                    cli,
                    t,
                    loops=info['loops'],
                    types_by_id=types_by_id,
                    items_by_type=items_by_type,
                    enums_by_type=enums_by_type,
                    baseline_keys=baseline_keys,
                    temporary=snapshot.temporary,
                    target=target,
                    pins=pin_tuple,
                )
            except UnregisteredTypeError:
                unregistered[t['name']] = 'not registered in target firmware (UnknownType)'
                continue
            tested.append(result.to_dict())

    return {
        'target': target,
        'mode': mode,
        'tested': tested,
        'excluded': excluded,
        'unregistered': unregistered,
        'skipped_insufficient_pins': skipped_pins,
    }
