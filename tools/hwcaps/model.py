"""Load and validate hwcaps/defs/ (registry, MCU specs and boards)."""

from __future__ import annotations

import importlib.util
import json
import re
import sys
import zlib
from pathlib import Path
from typing import Any

import stm32_xml
import yaml

SNAKE_RE = re.compile(r"^[a-z][a-z0-9_]*$")
PERIPHERALS = ("gpio", "timer", "mcpwm", "pcnt", "ledc", "i2c", "spi", "uart", "pwm_slice", "pio", "hrtim", "octospi")
# Board pin flags, in hwcaps::pin_flag bit order.
PIN_FLAGS = {
    "reserved": 0x01,
    "board_used": 0x02,
    "strap": 0x04,
    "unsafe_at_reset": 0x08,
    "input_only": 0x10,
    "link_only": 0x20,
}
LABEL_RE = re.compile(r"^[A-Za-z0-9_ ()./+-]{1,32}$")
FLASH_BUSES = ("spi", "octospi")
ROOT = Path(__file__).resolve().parents[2]
DEFAULT_PROTOCOL_DEFS = ROOT / "protocol" / "defs"
# Links of a main controller: its board carries the factory layout (D-89).
MAIN_TRANSPORTS = ("uart", "usb_cdc")
INSTANCE_LABEL_RE = re.compile(r"^[A-Za-z0-9_ ()./+-]{1,16}$")  # core::kLabelBytes is 16
NO_LOOP = 0xFF  # hwcaps::kNoLoop, core::kNoLoop
LOOP_TYPE = "loop"


class SpecError(Exception):
    pass


def fail(where: str, msg: str) -> None:
    raise SpecError(f"{where}: {msg}")


def is_int(v: Any) -> bool:
    return isinstance(v, int) and not isinstance(v, bool)


def pascal(snake: str) -> str:
    return "".join(part.capitalize() for part in snake.split("_") if part)


def canonical_crc32(payload: Any) -> int:
    encoded = json.dumps(payload, sort_keys=True, separators=(",", ":"), ensure_ascii=True).encode("ascii")
    return zlib.crc32(encoded) & 0xFFFFFFFF


class _UniqueKeyLoader(yaml.SafeLoader):
    """SafeLoader that refuses a mapping holding the same key twice (PyYAML keeps the last)."""


def _construct_unique_mapping(loader: yaml.SafeLoader, node: yaml.MappingNode, deep: bool = False) -> Any:
    seen: set[Any] = set()
    for key_node, _ in node.value:
        if key_node.tag == "tag:yaml.org,2002:merge":
            continue
        key = loader.construct_object(key_node, deep=True)
        try:
            duplicate = key in seen
        except TypeError:
            continue  # unhashable: construct_mapping reports it
        if duplicate:
            raise yaml.constructor.ConstructorError(
                "while constructing a mapping", node.start_mark, f"found duplicate key {key!r}", key_node.start_mark
            )
        seen.add(key)
    return loader.construct_mapping(node, deep=deep)


_UniqueKeyLoader.add_constructor(yaml.resolver.BaseResolver.DEFAULT_MAPPING_TAG, _construct_unique_mapping)


def _load_yaml(path: Path) -> Any:
    try:
        return yaml.load(path.read_text(encoding="utf-8"), Loader=_UniqueKeyLoader)
    except (OSError, yaml.YAMLError) as exc:
        raise SpecError(f"{path.name}: {exc}") from exc


def _check_enum_map(where: str, raw: Any, *, max_val: int) -> list[dict[str, Any]]:
    if not isinstance(raw, dict) or not raw:
        fail(where, "must be a non-empty mapping of name: value")
    seen_vals: set[int] = set()
    seen_pascal: set[str] = set()
    out: list[dict[str, Any]] = []
    for name, val in raw.items():
        if not isinstance(name, str) or not SNAKE_RE.match(name) or name == "aux":
            fail(where, f"invalid enum key {name!r}")
        if not is_int(val) or not 0 <= val <= max_val:
            fail(where, f"{name}: value must be 0..{max_val}")
        if val in seen_vals:
            fail(where, f"duplicate value {val} for '{name}'")
        p = pascal(name)
        if p in seen_pascal:
            fail(where, f"'{name}' collides in PascalCase")
        seen_vals.add(val)
        seen_pascal.add(p)
        out.append({"name": name, "pascal": p, "value": val})
    out.sort(key=lambda e: e["value"])
    return out


def load_registry(path: Path) -> dict[str, Any]:
    doc = _load_yaml(path)
    if not isinstance(doc, dict):
        fail(path.name, "must be a mapping")
    allowed = {"mcu_kinds", "board_ids", "link_transports"}
    if set(doc) != allowed:
        fail(path.name, f"keys must be exactly {sorted(allowed)}")

    mcu_kinds = _check_enum_map(f"{path.name}: mcu_kinds", doc["mcu_kinds"], max_val=0xFF)
    board_ids = _check_enum_map(f"{path.name}: board_ids", doc["board_ids"], max_val=0xFFFF)
    link_transports = _check_enum_map(f"{path.name}: link_transports", doc["link_transports"], max_val=0xFF)

    for label, entries in (
        ("mcu_kinds", mcu_kinds),
        ("board_ids", board_ids),
        ("link_transports", link_transports),
    ):
        if not any(e["name"] == "unknown" and e["value"] == 0 for e in entries) and not (
            label == "link_transports" and any(e["name"] == "none" and e["value"] == 0 for e in entries)
        ):
            fail(path.name, f"{label}: value 0 must be 'unknown' (or 'none' for link_transports)")

    payload = {
        "mcu_kinds": mcu_kinds,
        "board_ids": board_ids,
        "link_transports": link_transports,
    }
    payload["hash"] = canonical_crc32(payload)
    return payload


def _load_pools(where: str, raw_pools: Any) -> list[dict[str, Any]]:
    if raw_pools is None:
        return []
    if not isinstance(raw_pools, list):
        fail(where, "'pools' must be a list")
    out: list[dict[str, Any]] = []
    seen_periph: set[str] = set()
    allowed = {"peripheral", "first_unit", "unit_count", "freq_first_unit", "freq_unit_count", "exclusive",
               "unit_cs_limits"}
    for idx, p in enumerate(raw_pools):
        pw = f"{where}.pools[{idx}]"
        if not isinstance(p, dict):
            fail(pw, "must be a mapping")
        extra = set(p) - allowed
        if extra:
            fail(pw, f"unknown keys: {sorted(extra)}")
        for req in ("peripheral", "first_unit", "unit_count"):
            if req not in p:
                fail(pw, f"missing '{req}'")
        periph = p["peripheral"]
        if periph not in PERIPHERALS or periph == "gpio":
            fail(pw, f"invalid pool peripheral {periph!r}")
        if periph in seen_periph:
            fail(pw, f"duplicate pool '{periph}'")
        seen_periph.add(periph)
        first_unit = p["first_unit"]
        unit_count = p["unit_count"]
        freq_first = p.get("freq_first_unit", 0)
        freq_count = p.get("freq_unit_count", 0)
        exclusive = p.get("exclusive", True)
        for label, v in (
            ("first_unit", first_unit),
            ("unit_count", unit_count),
            ("freq_first_unit", freq_first),
            ("freq_unit_count", freq_count),
        ):
            if not is_int(v) or not 0 <= v <= 254:
                fail(pw, f"'{label}' must be 0..254")
        if unit_count == 0 or first_unit + unit_count > 255:
            fail(pw, "unit range invalid")
        if freq_first + freq_count > 255:
            fail(pw, "freq unit range invalid")
        if not isinstance(exclusive, bool):
            fail(pw, "'exclusive' must be true/false")
        cs_limits = p.get("unit_cs_limits")
        if cs_limits is not None:
            if not isinstance(cs_limits, list) or len(cs_limits) != unit_count:
                fail(pw, f"'unit_cs_limits' must be a list of length {unit_count}")
            for v in cs_limits:
                if not is_int(v) or not 0 <= v <= 254:
                    fail(pw, "'unit_cs_limits' entries must be 0..254")
        entry: dict[str, Any] = {
            "peripheral": periph,
            "first_unit": first_unit,
            "unit_count": unit_count,
            "freq_first_unit": freq_first,
            "freq_unit_count": freq_count,
            "exclusive": exclusive,
        }
        if cs_limits is not None:
            entry["unit_cs_limits"] = list(cs_limits)
        out.append(entry)
    return out


def _load_manual_pins(where: str, raw_ranges: Any) -> list[dict[str, Any]]:
    if not isinstance(raw_ranges, list) or not raw_ranges:
        fail(where, "'pin_ranges' must be a non-empty list")
    codes: set[int] = set()
    for idx, r in enumerate(raw_ranges):
        rw = f"{where}.pin_ranges[{idx}]"
        if not isinstance(r, dict) or set(r) != {"first", "last"}:
            fail(rw, "must have exactly 'first' and 'last'")
        first, last = r["first"], r["last"]
        if not is_int(first) or not is_int(last) or not 0 <= first <= last <= 254:
            fail(rw, "first/last must satisfy 0 <= first <= last <= 254")
        for c in range(first, last + 1):
            if c in codes:
                fail(rw, f"overlapping pin code {c}")
            codes.add(c)
    return [{"code": c, "name": f"GPIO{c}", "flags": 0, "alt_funcs": []} for c in sorted(codes)]


def load_mcu(path: Path, vendor_dir: Path, valid_kinds: set[str]) -> dict[str, Any]:
    doc = _load_yaml(path)
    where = path.name
    if not isinstance(doc, dict):
        fail(where, "must be a mapping")
    required = {"name", "kind", "part", "source", "cores", "flash_kb", "ram_kb", "gpio_matrix"}
    allowed = required | {"pin_ranges", "pools", "mcu_xml", "encoder_timers"}
    extra = set(doc) - allowed
    if extra:
        fail(where, f"unknown keys: {sorted(extra)}")
    missing = required - set(doc)
    if missing:
        fail(where, f"missing keys: {sorted(missing)}")

    name = doc["name"]
    if not isinstance(name, str) or not SNAKE_RE.match(name) or name == "aux":
        fail(where, f"invalid name {name!r}")
    if path.stem != name:
        fail(where, f"file must be named '{name}.yaml'")
    kind = doc["kind"]
    if kind not in valid_kinds or kind == "unknown":
        fail(where, f"unknown or invalid kind {kind!r}")
    part = doc["part"]
    if not isinstance(part, str) or not part:
        fail(where, "'part' must be a non-empty string")
    for k, lo, hi in (("cores", 1, 8), ("flash_kb", 1, 1024 * 1024), ("ram_kb", 1, 1024 * 1024)):
        if not is_int(doc[k]) or not lo <= doc[k] <= hi:
            fail(where, f"'{k}' must be {lo}..{hi}")
    if not isinstance(doc["gpio_matrix"], bool):
        fail(where, "'gpio_matrix' must be true/false")

    source = doc["source"]
    if source == "manual":
        pins = _load_manual_pins(where, doc.get("pin_ranges"))
        pools = _load_pools(where, doc.get("pools"))
    elif source == "stm32_open_pin_data":
        mcu_xml = doc.get("mcu_xml")
        if not isinstance(mcu_xml, str) or not mcu_xml:
            fail(where, "stm32_open_pin_data source requires 'mcu_xml'")
        enc_raw = doc.get("encoder_timers", [])
        if not isinstance(enc_raw, list) or any(not is_int(t) or t <= 0 for t in enc_raw):
            fail(where, "'encoder_timers' must be a list of positive integers")
        try:
            pins = stm32_xml.parse_stm32_mcu(vendor_dir, mcu_xml, set(enc_raw))
        except stm32_xml.XmlParseError as exc:
            raise SpecError(f"{where}: {exc}") from exc
        pools = _load_pools(where, doc.get("pools"))
    else:
        fail(where, f"unsupported source {source!r}")

    mcu = {
        "name": name,
        "pascal": pascal(name),
        "kind": kind,
        "kind_pascal": pascal(kind),
        "part": part,
        "cores": doc["cores"],
        "flash_kb": doc["flash_kb"],
        "ram_kb": doc["ram_kb"],
        "gpio_matrix": doc["gpio_matrix"],
        "pins": pins,
        "pools": pools,
    }
    mcu["hash"] = canonical_crc32(mcu)
    return mcu


def _board_pin(where: str, pins_by_name: dict[str, dict[str, Any]], name: Any) -> dict[str, Any]:
    if not isinstance(name, str) or name not in pins_by_name:
        fail(where, f"unknown pin {name!r}")
    return pins_by_name[name]


def _label(where: str, raw: Any) -> str:
    if not isinstance(raw, str) or not LABEL_RE.match(raw):
        fail(where, f"label {raw!r} must be 1..32 of A-Z a-z 0-9 _ space ( ) . / + -")
    return raw


def load_protocol_types(protocol_dir: Path) -> dict[str, dict[str, Any]]:
    """The module types from `protocol/defs/` (tools/gen), by type name."""
    path = ROOT / "tools" / "gen" / "model.py"
    spec = importlib.util.spec_from_file_location("drivelink_protocol_model", path)
    mod = importlib.util.module_from_spec(spec)
    sys.modules[spec.name] = mod
    spec.loader.exec_module(mod)
    try:
        defs = mod.load_defs(protocol_dir)
    except mod.SpecError as exc:
        raise SpecError(f"protocol defs: {exc}") from exc
    return {t["type"]: t for t in defs["types"]}


def _param_bits(where: str, item: dict[str, Any], raw: Any, pins_by_name: dict[str, dict[str, Any]],
                module_pin: Any) -> int:
    """The slot bits of `raw` for param `item`, checked against its type and range."""
    name = item["name"]
    if "gpio" in item["flags"]:
        if raw is None:
            return 0xFF  # kNoGpio
        code = _board_pin(f"{where}: {name}", pins_by_name, raw)["code"]
        if not module_pin(code):
            fail(where, f"{name}: pin {raw} is not a module pin on this board")
        return code
    if "hw_unit" in item["flags"]:
        if raw is None:
            return 0xFF
        if not is_int(raw) or not 0 <= raw <= 254:
            fail(where, f"{name}: a unit is 0..254 or null")
        return raw
    vtype = item["type"]
    if vtype == "enum":
        names = {v["name"]: v["value"] for v in item["values"]}
        if raw not in names:
            fail(where, f"{name}: {raw!r} is not one of {', '.join(names)}")
        return names[raw]
    if vtype == "bool":
        if not isinstance(raw, bool):
            fail(where, f"{name}: must be true or false")
        return int(raw)
    if vtype == "f32" or not is_int(raw):
        fail(where, f"{name}: must be an integer (no {vtype} values in a default layout)")
    if (item["has_min"] and raw < item["min"]) or (item["has_max"] and raw > item["max"]):
        fail(where, f"{name}: {raw} is outside {item['min']}..{item['max']}")
    lo, hi = {"u8": (0, 0xFF), "u16": (0, 0xFFFF), "u32": (0, 0xFFFFFFFF), "i32": (-(2**31), 2**31 - 1)}[vtype]
    if not lo <= raw <= hi:
        fail(where, f"{name}: {raw} is outside the {vtype} range")
    return raw & 0xFFFFFFFF


def load_default_layout(where: str, raw: Any, types: dict[str, dict[str, Any]], mcu: dict[str, Any],
                        module_pin: Any) -> list[dict[str, Any]]:
    """Check a board's `default_layout` (D-89) and resolve its names to ids.

    Each entry is `{type, instance, label, loop?, params?}`: loops (type `loop`)
    take no `loop`, module instances name one of the layout's loops. Params are
    by name; pins by pin name (null for none), enums by value name. What the
    device checks besides (pin functions, units, capacity) runs in the native
    tests, which boot every board's default layout."""
    if not isinstance(raw, list) or not raw:
        fail(where, "must be a non-empty list of instances")
    pins_by_name = {p["name"]: p for p in mcu["pins"]}
    entries: list[dict[str, Any]] = []
    loops: dict[int, bool] = {}  # loop instance: realtime
    seen: set[tuple[int, int]] = set()
    labels: set[str] = set()
    for idx, e in enumerate(raw):
        ew = f"{where}[{idx}]"
        if not isinstance(e, dict) or not {"type", "instance", "label"} <= set(e) or set(e) - {"type", "instance", "label", "loop", "params"}:
            fail(ew, "must have type, instance and label, and may have loop and params")
        t = types.get(e["type"]) if isinstance(e["type"], str) else None
        if t is None or t["type_id"] == 0:
            fail(ew, f"unknown module type {e['type']!r}")
        inst = e["instance"]
        if not is_int(inst) or not 0 <= inst <= 254:
            fail(ew, "'instance' must be 0..254")
        if (t["type_id"], inst) in seen:
            fail(ew, f"{t['type']} instance {inst} is listed twice")
        seen.add((t["type_id"], inst))
        label = e["label"]
        if not isinstance(label, str) or not INSTANCE_LABEL_RE.match(label):
            fail(ew, "'label' must be 1..16 of A-Z a-z 0-9 _ space ( ) . / + -")
        if label in labels:
            fail(ew, f"label {label!r} is used twice")
        labels.add(label)
        raw_params = e.get("params", {})
        if not isinstance(raw_params, dict):
            fail(ew, "'params' must be a mapping of param name: value")
        items = {i["name"]: i for i in t["items"] if i["kind"] == "param" and not i["retired"]}
        params: list[dict[str, int]] = []
        for pname, pval in raw_params.items():
            item = items.get(pname)
            if item is None or "read_only" in item["flags"]:
                fail(ew, f"{t['type']} has no settable param {pname!r}")
            text = "none" if pval is None else str(pval).lower() if isinstance(pval, bool) else str(pval)
            params.append({"id": item["id"], "name": pname, "text": text,
                           "value": _param_bits(ew, item, pval, pins_by_name, module_pin)})
        params.sort(key=lambda prm: prm["id"])
        if t["type"] == LOOP_TYPE:
            if "loop" in e:
                fail(ew, "a loop runs in no loop: remove 'loop'")
            loop = NO_LOOP
            values = {prm["name"]: prm["value"] for prm in params}
            core = values.get("core")
            core_any = next(v["value"] for v in items["core"]["values"] if v["name"] == "any")
            if core is not None and core != core_any and core >= mcu["cores"]:
                fail(ew, f"core {core} is not on the {mcu['part']} ({mcu['cores']} core(s))")
            loops[inst] = bool(values.get("realtime", items["realtime"]["default_bits"]))
        else:
            loop = e.get("loop")
            if not is_int(loop) or loop not in loops:
                fail(ew, f"'loop' must name a loop listed before it, not {loop!r}")
            if t["loops"] and ("realtime" if loops[loop] else "non_realtime") not in t["loops"]:
                fail(ew, f"{t['type']} can't run in loop {loop}")
        entries.append({"type": t["type"], "type_id": t["type_id"], "instance": inst, "loop": loop, "label": label,
                        "params": params})
    return entries


def load_board(path: Path, registry: dict[str, Any], mcus: dict[str, dict[str, Any]],
               types: dict[str, dict[str, Any]]) -> dict[str, Any]:
    doc = _load_yaml(path)
    where = path.name
    if not isinstance(doc, dict):
        fail(where, "must be a mapping")
    required = {"name", "title", "mcu", "link", "pins"}
    allowed = required | {"led", "external_flash", "default_layout"}
    extra = set(doc) - allowed
    if extra:
        fail(where, f"unknown keys: {sorted(extra)}")
    missing = required - set(doc)
    if missing:
        fail(where, f"missing keys: {sorted(missing)}")

    name = doc["name"]
    board_ids = {e["name"]: e for e in registry["board_ids"]}
    if not isinstance(name, str) or name not in board_ids or name == "unknown":
        fail(where, f"name {name!r} is not a board id in registry.yaml")
    if path.stem != name:
        fail(where, f"file must be named '{name}.yaml'")
    title = doc["title"]
    if not isinstance(title, str) or not title or '"' in title or "\\" in title or not title.isascii():
        fail(where, "'title' must be a non-empty ASCII string without quotes or backslashes")
    mcu = mcus.get(doc["mcu"]) if isinstance(doc["mcu"], str) else None
    if mcu is None:
        fail(where, f"unknown mcu {doc['mcu']!r}")
    pins_by_name = {p["name"]: p for p in mcu["pins"]}

    raw_pins = doc["pins"]
    if not isinstance(raw_pins, dict) or not raw_pins:
        fail(where, "'pins' must be a non-empty mapping of pin name: {flags, label}")
    overlays: dict[int, dict[str, Any]] = {}
    for pin_name, entry in raw_pins.items():
        pw = f"{where}: pins.{pin_name}"
        pin = _board_pin(pw, pins_by_name, pin_name)
        if not isinstance(entry, dict) or set(entry) != {"flags", "label"}:
            fail(pw, "must have exactly 'flags' and 'label'")
        flags_raw = entry["flags"]
        if not isinstance(flags_raw, list) or not flags_raw:
            fail(pw, "'flags' must be a non-empty list")
        if len(set(map(str, flags_raw))) != len(flags_raw):
            fail(pw, "duplicate flag")
        flags = 0
        for f in flags_raw:
            if f not in PIN_FLAGS:
                fail(pw, f"unknown flag {f!r} (one of {sorted(PIN_FLAGS)})")
            flags |= PIN_FLAGS[f]
        if flags & PIN_FLAGS["reserved"] and flags != PIN_FLAGS["reserved"]:
            fail(pw, "'reserved' can't be combined with other flags")
        overlays[pin["code"]] = {"code": pin["code"], "pin": pin_name, "flags": flags, "label": _label(pw, entry["label"])}

    def overlay_flags(code: int) -> int:
        return overlays[code]["flags"] if code in overlays else 0

    link = doc["link"]
    lw = f"{where}: link"
    if not isinstance(link, dict) or "transport" not in link:
        fail(lw, "must be a mapping with 'transport'")
    transports = {e["name"]: e for e in registry["link_transports"]}
    transport = link["transport"]
    if transport not in transports:
        fail(lw, f"unknown transport {transport!r}")
    link_tx = link_rx = None
    if transport == "uart":
        if set(link) != {"transport", "tx", "rx"}:
            fail(lw, "uart needs exactly 'transport', 'tx' and 'rx'")
        link_tx = _board_pin(lw, pins_by_name, link["tx"])["code"]
        link_rx = _board_pin(lw, pins_by_name, link["rx"])["code"]
        if link_tx == link_rx:
            fail(lw, "tx and rx must differ")
    elif set(link) != {"transport"}:
        fail(lw, f"{transport} takes no pins here; mark its pins 'link_only'")
    link_only = {c for c, o in overlays.items() if o["flags"] & PIN_FLAGS["link_only"]}
    if transport == "uart" and link_only != {link_tx, link_rx}:
        fail(lw, "the uart tx and rx pins must be exactly the 'link_only' pins")
    if transport in ("none", "usb_cdc") and link_only:
        fail(lw, f"{transport} has no pins, so no pin may be 'link_only'")
    slave_pins = {"spi_slave": 4, "i2c_slave": 2}  # CS/MOSI/SCLK/MISO; SDA/SCL
    if transport in slave_pins and len(link_only) != slave_pins[transport]:
        fail(lw, f"{transport} needs exactly its {slave_pins[transport]} pins marked 'link_only'")

    led_pin = None
    led_active_high = True
    if "led" in doc:
        led = doc["led"]
        if not isinstance(led, dict) or set(led) != {"pin", "active"} or led["active"] not in ("high", "low"):
            fail(f"{where}: led", "must be {pin, active: high|low}")
        led_pin = _board_pin(f"{where}: led", pins_by_name, led["pin"])["code"]
        led_active_high = led["active"] == "high"
        if not overlay_flags(led_pin) & (PIN_FLAGS["reserved"] | PIN_FLAGS["board_used"]):
            fail(f"{where}: led", "the LED pin must be 'reserved' or 'board_used'")

    flashes: list[dict[str, Any]] = []
    raw_flash = doc.get("external_flash", [])
    if not isinstance(raw_flash, list):
        fail(f"{where}: external_flash", "must be a list")
    for idx, fl in enumerate(raw_flash):
        fw = f"{where}: external_flash[{idx}]"
        if not isinstance(fl, dict) or set(fl) != {"part", "bus", "unit", "size_kb", "pins"}:
            fail(fw, "must have exactly part, bus, unit, size_kb and pins")
        if not isinstance(fl["part"], str) or not LABEL_RE.match(fl["part"]):
            fail(fw, "invalid 'part'")
        if fl["bus"] not in FLASH_BUSES:
            fail(fw, f"'bus' must be one of {list(FLASH_BUSES)}")
        if not is_int(fl["unit"]) or not 0 <= fl["unit"] <= 254:
            fail(fw, "'unit' must be 0..254")
        if not is_int(fl["size_kb"]) or not 1 <= fl["size_kb"] <= 1024 * 1024:
            fail(fw, "'size_kb' must be 1..1048576")
        if not isinstance(fl["pins"], list) or not fl["pins"]:
            fail(fw, "'pins' must be a non-empty list")
        for pn in fl["pins"]:
            code = _board_pin(fw, pins_by_name, pn)["code"]
            if overlay_flags(code) != PIN_FLAGS["reserved"]:
                fail(fw, f"flash pin {pn} must be 'reserved'")
        flashes.append({"part": fl["part"], "bus": fl["bus"], "unit": fl["unit"], "size_kb": fl["size_kb"]})

    is_main = transport in MAIN_TRANSPORTS
    if is_main and "default_layout" not in doc:
        fail(where, f"a {transport} board is a main controller and needs a 'default_layout'")
    if not is_main and "default_layout" in doc:
        fail(where, f"a {transport} board is an aux controller and takes no 'default_layout'")
    default_layout: list[dict[str, Any]] = []
    if is_main:
        def module_pin(code: int) -> bool:
            return not overlay_flags(code) & (PIN_FLAGS["reserved"] | PIN_FLAGS["link_only"])

        default_layout = load_default_layout(f"{where}: default_layout", doc["default_layout"], types, mcu, module_pin)

    board = {
        "name": name,
        "pascal": pascal(name),
        "title": title,
        "mcu": mcu["name"],
        "mcu_pascal": mcu["pascal"],
        "link_transport": transport,
        "link_transport_pascal": transports[transport]["pascal"],
        "link_tx": link_tx,
        "link_rx": link_rx,
        "led_pin": led_pin,
        "led_active_high": led_active_high,
        "external_flash": flashes,
        "overlays": [overlays[c] for c in sorted(overlays)],
    }
    if default_layout:  # in the hash only where there is one, so aux board hashes stay
        board["default_layout"] = default_layout
    board["hash"] = canonical_crc32({"registry": registry["hash"], "mcu": mcu["hash"], "board": board})
    board.setdefault("default_layout", [])
    return board


def load_hwcaps_defs(defs_dir: Path, vendor_dir: Path, protocol_dir: Path = DEFAULT_PROTOCOL_DEFS) -> dict[str, Any]:
    reg_path = defs_dir / "registry.yaml"
    if not reg_path.is_file():
        fail("defs", "missing registry.yaml")
    registry = load_registry(reg_path)
    valid_kinds = {e["name"] for e in registry["mcu_kinds"]}

    mcus_dir = defs_dir / "mcus"
    if not mcus_dir.is_dir():
        fail("defs", "missing mcus/ directory")
    mcus: list[dict[str, Any]] = []
    seen_names: set[str] = set()
    seen_parts: set[str] = set()
    for p in sorted(mcus_dir.glob("*.yaml")):
        mcu = load_mcu(p, vendor_dir, valid_kinds)
        if mcu["name"] in seen_names:
            fail(p.name, f"duplicate MCU name '{mcu['name']}'")
        if mcu["part"] in seen_parts:
            fail(p.name, f"duplicate MCU part '{mcu['part']}'")
        seen_names.add(mcu["name"])
        seen_parts.add(mcu["part"])
        mcus.append(mcu)
    if not mcus:
        fail("defs", "no MCU specs found under mcus/")

    boards_dir = defs_dir / "boards"
    if not boards_dir.is_dir():
        fail("defs", "missing boards/ directory")
    mcus_by_name = {m["name"]: m for m in mcus}
    types = load_protocol_types(protocol_dir)
    boards = [load_board(p, registry, mcus_by_name, types) for p in sorted(boards_dir.glob("*.yaml"))]
    expected = {e["name"] for e in registry["board_ids"]} - {"unknown"}
    found = {b["name"] for b in boards}
    if found != expected:
        fail("defs", f"board files must match registry board_ids; missing {sorted(expected - found)}")
    boards.sort(key=lambda b: next(e["value"] for e in registry["board_ids"] if e["name"] == b["name"]))
    return {"registry": registry, "mcus": mcus, "boards": boards}
