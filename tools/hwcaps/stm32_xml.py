"""Parse STMicroelectronics STM32_open_pin_data XML files into normalized pins."""

from __future__ import annotations

import re
import xml.etree.ElementTree as ET
from pathlib import Path
from typing import Any

PIN_NAME_RE = re.compile(r"^P([A-K])(\d+)(?:$|[-\s(/]|_C$)")
AF_VALUE_RE = re.compile(r"^GPIO_AF(\d+)_")

TIM_SIG_RE = re.compile(r"^TIM(\d+)_CH([1-4])$")
I2C_SIG_RE = re.compile(r"^I2C(\d+)_(SDA|SCL)$")
SPI_SIG_RE = re.compile(r"^SPI(\d+)_(SCK|MOSI|MISO|NSS)$")
UART_SIG_RE = re.compile(r"^(?:USART|UART)(\d+)_(TX|RX)$")

FUNCTION_SORT_ORDER = {
    "motor_pwm": 0,
    "servo_pwm": 1,
    "encoder_a": 2,
    "encoder_b": 3,
    "i2c_sda": 4,
    "i2c_scl": 5,
    "spi_sclk": 6,
    "spi_mosi": 7,
    "spi_miso": 8,
    "spi_nss": 9,
    "uart_tx": 10,
    "uart_rx": 11,
}


class XmlParseError(Exception):
    pass


def _ns(elem: ET.Element) -> str:
    return elem.tag[: elem.tag.index("}") + 1] if elem.tag.startswith("{") else ""


def normalize_pin_name(raw_name: str) -> tuple[str, int] | None:
    """Normalize CubeMX pin name like 'PC14-OSC32_IN' or 'PC2_C' -> ('PC14', 0x2E)."""
    m = PIN_NAME_RE.match(raw_name)
    if not m:
        return None
    port_char = m.group(1)
    pin_num = int(m.group(2))
    if not 0 <= pin_num <= 15:
        return None
    port_idx = ord(port_char) - ord("A")
    code = (port_idx << 4) | pin_num
    return f"P{port_char}{pin_num}", code


def _map_signal(sig_name: str, af: int, encoder_timers: set[int]) -> list[dict[str, Any]]:
    """Map an STM32 pin signal name + AF number to normalized PinAltFunc entries."""
    out: list[dict[str, Any]] = []

    if m := TIM_SIG_RE.match(sig_name):
        unit = int(m.group(1))
        ch = int(m.group(2))
        out.append({"fn": "motor_pwm", "peripheral": "timer", "unit": unit, "channel": ch, "alt_func": af})
        out.append({"fn": "servo_pwm", "peripheral": "timer", "unit": unit, "channel": ch, "alt_func": af})
        if unit in encoder_timers and ch in (1, 2):
            out.append({"fn": "encoder_a", "peripheral": "timer", "unit": unit, "channel": ch, "alt_func": af})
            out.append({"fn": "encoder_b", "peripheral": "timer", "unit": unit, "channel": ch, "alt_func": af})
        return out

    if m := I2C_SIG_RE.match(sig_name):
        unit = int(m.group(1))
        fn = "i2c_sda" if m.group(2) == "SDA" else "i2c_scl"
        out.append({"fn": fn, "peripheral": "i2c", "unit": unit, "channel": 0, "alt_func": af})
        return out

    if m := SPI_SIG_RE.match(sig_name):
        unit = int(m.group(1))
        suffix = m.group(2)
        fn_map = {
            "SCK": "spi_sclk",
            "MOSI": "spi_mosi",
            "MISO": "spi_miso",
            "NSS": "spi_nss",
        }
        out.append({"fn": fn_map[suffix], "peripheral": "spi", "unit": unit, "channel": 0, "alt_func": af})
        return out

    if m := UART_SIG_RE.match(sig_name):
        unit = int(m.group(1))
        fn = "uart_tx" if m.group(2) == "TX" else "uart_rx"
        out.append({"fn": fn, "peripheral": "uart", "unit": unit, "channel": 0, "alt_func": af})
        return out

    return out


def _load_gpio_modes(modes_path: Path) -> tuple[dict[str, dict[str, list[int]]], dict[str, dict[str, list[int]]]]:
    if not modes_path.is_file():
        raise XmlParseError(f"missing GPIO modes XML: {modes_path}")
    root = ET.parse(modes_path).getroot()
    ns = _ns(root)

    by_raw: dict[str, dict[str, list[int]]] = {}
    by_norm: dict[str, dict[str, list[int]]] = {}
    for gp in root.findall(ns + "GPIO_Pin"):
        raw = gp.attrib.get("Name", "")
        if not raw:
            continue
        sigs: dict[str, list[int]] = {}
        for ps in gp.findall(ns + "PinSignal"):
            sname = ps.attrib.get("Name", "")
            if not sname:
                continue
            afs: list[int] = []
            for sp in ps.findall(ns + "SpecificParameter"):
                if sp.attrib.get("Name") == "GPIO_AF":
                    for pv in sp.findall(ns + "PossibleValue"):
                        m = AF_VALUE_RE.match((pv.text or "").strip())
                        if m:
                            afs.append(int(m.group(1)))
            if afs:
                sigs[sname] = sorted(set(afs))
        by_raw[raw] = sigs
        parsed = normalize_pin_name(raw)
        if parsed is not None:
            by_norm.setdefault(parsed[0], sigs)
    return by_raw, by_norm


def parse_stm32_mcu(vendor_dir: Path, mcu_xml_rel: str, encoder_timers: set[int]) -> list[dict[str, Any]]:
    """Parse an STM32_open_pin_data MCU XML + its GPIO Modes XML into sorted pin dicts."""
    mcu_path = vendor_dir / "stm32_open_pin_data" / mcu_xml_rel
    if not mcu_path.is_file():
        raise XmlParseError(f"missing MCU XML: {mcu_path}")
    root = ET.parse(mcu_path).getroot()
    ns = _ns(root)

    gpio_ver = None
    for ip in root.findall(ns + "IP"):
        if ip.attrib.get("Name") == "GPIO":
            gpio_ver = ip.attrib.get("Version")
            break
    if not gpio_ver:
        raise XmlParseError(f"{mcu_xml_rel}: missing <IP Name='GPIO'/>")

    modes_path = vendor_dir / "stm32_open_pin_data" / "mcu" / "IP" / f"GPIO-{gpio_ver}_Modes.xml"
    by_raw, by_norm = _load_gpio_modes(modes_path)

    pins_by_code: dict[int, dict[str, Any]] = {}
    for pin_el in root.findall(ns + "Pin"):
        if pin_el.attrib.get("Type") != "I/O":
            continue
        raw_name = pin_el.attrib.get("Name", "")
        parsed = normalize_pin_name(raw_name)
        if parsed is None:
            raise XmlParseError(f"{mcu_xml_rel}: cannot normalize I/O pin name {raw_name!r}")
        norm_name, code = parsed
        if code in pins_by_code:
            raise XmlParseError(f"{mcu_xml_rel}: duplicate pin {norm_name} (code 0x{code:02X})")

        modes = by_raw.get(raw_name)
        if modes is None:
            modes = by_norm.get(norm_name)
        if modes is None:
            raise XmlParseError(f"{mcu_xml_rel}: pin {raw_name} not found in {modes_path.name}")

        afs_set: set[tuple[int, str, str, int, int, int]] = set()
        for sig_el in pin_el.findall(ns + "Signal"):
            sig_name = sig_el.attrib.get("Name", "")
            for af_num in modes.get(sig_name, ()):
                for mapped in _map_signal(sig_name, af_num, encoder_timers):
                    afs_set.add(
                        (
                            FUNCTION_SORT_ORDER[mapped["fn"]],
                            mapped["fn"],
                            mapped["peripheral"],
                            mapped["unit"],
                            mapped["channel"],
                            mapped["alt_func"],
                        )
                    )

        alt_funcs = [
            {
                "fn": fn,
                "peripheral": periph,
                "unit": unit,
                "channel": ch,
                "alt_func": af,
            }
            for _, fn, periph, unit, ch, af in sorted(afs_set)
        ]
        pins_by_code[code] = {
            "code": code,
            "name": norm_name,
            "flags": 0,
            "alt_funcs": alt_funcs,
        }

    return [pins_by_code[c] for c in sorted(pins_by_code)]
