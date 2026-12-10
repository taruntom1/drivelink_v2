"""Load and validate hwcaps/defs/ (registry and MCU specs)."""

from __future__ import annotations

import json
import re
import zlib
from pathlib import Path
from typing import Any

import stm32_xml
import yaml

SNAKE_RE = re.compile(r"^[a-z][a-z0-9_]*$")
PERIPHERALS = ("gpio", "timer", "mcpwm", "pcnt", "ledc", "i2c", "spi", "uart", "pwm_slice", "pio", "hrtim")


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


def _load_yaml(path: Path) -> Any:
    try:
        return yaml.safe_load(path.read_text(encoding="utf-8"))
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
    allowed = {"peripheral", "first_unit", "unit_count", "freq_first_unit", "freq_unit_count", "exclusive"}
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
        out.append(
            {
                "peripheral": periph,
                "first_unit": first_unit,
                "unit_count": unit_count,
                "freq_first_unit": freq_first,
                "freq_unit_count": freq_count,
                "exclusive": exclusive,
            }
        )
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


def load_hwcaps_defs(defs_dir: Path, vendor_dir: Path) -> dict[str, Any]:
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

    return {"registry": registry, "mcus": mcus}
