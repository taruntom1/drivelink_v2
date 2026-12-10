"""Parse and validate a bench inventory TOML file (bench.local.toml)."""
from __future__ import annotations

from collections.abc import Iterable
from dataclasses import dataclass, field
import hashlib
from pathlib import Path
import re
import tomllib

from .endpoints import find_port

KNOWN_TAGS = frozenset({'bare', 'console', 'aux-pair', 'fixture', 'imu', 'motor', 'servo'})
DEFAULT_INVENTORY_PATH = Path('bench.local.toml')
_DEVICE_ID_RE = re.compile(r'^[0-9a-fA-F]{12}$')
_MAX_GPIO = 48
# Mirrors the S3 devkit's board table (hwcaps/defs/boards/esp32s3_devkit.yaml,
# docs/boards/esp32s3_devkit.md): pins no module may claim (nonexistent 22-25,
# USB 19-20, flash/PSRAM 26-37, UART0 43-44). A unit test keeps the two in step.
RESERVED_GPIOS = frozenset({19, 20, *range(22, 38), 43, 44})


@dataclass(frozen=True)
class PortSpec:
    role: str
    usb_serial: str | None = None
    port: str | None = None

    def resolve(self) -> str:
        """Resolve the serial port name via USB serial number or explicit port."""
        if self.usb_serial is not None:
            resolved = find_port(self.usb_serial)
            if resolved is None:
                raise RuntimeError(
                    f'serial port for {self.role!r} (usb_serial={self.usb_serial!r}) not found'
                )
            return resolved
        assert self.port is not None
        return self.port


@dataclass(frozen=True)
class MainBoard:
    device_id: str
    protocol: PortSpec
    console: PortSpec | None = None


@dataclass(frozen=True)
class AuxBoard:
    console: PortSpec
    images: tuple[str, ...] = ()


@dataclass(frozen=True)
class Harness:
    revision: str
    unconnected: tuple[int, ...] = ()
    roles: dict[str, int] = field(default_factory=dict)


@dataclass(frozen=True)
class Equipment:
    tags: tuple[str, ...]
    driver_supply: bool = False
    motor: bool = False


@dataclass(frozen=True)
class FixtureSpec:
    usb_serial: str | None = None
    port: str | None = None


@dataclass(frozen=True)
class Inventory:
    name: str
    path: Path
    sha256: str
    main: MainBoard
    aux: AuxBoard | None
    harness: Harness
    equipment: Equipment
    fixture: FixtureSpec | None = None

    def has_tag(self, tag: str) -> bool:
        return tag in self.equipment.tags

    def missing_tags(self, needs: Iterable[str]) -> list[str]:
        return [tag for tag in needs if tag not in self.equipment.tags]

    def missing_drive_roles(self, drives: Iterable[str]) -> list[str]:
        return [role for role in drives if role not in self.harness.roles]

    def pin_for(self, role: str) -> int:
        if role not in self.harness.roles:
            raise KeyError(f'harness role {role!r} is not declared in {self.path}')
        return self.harness.roles[role]

    def pool_pins(self, eligible):
        return tuple(pin for pin in eligible if pin in self.harness.unconnected)

    def unattended_pin_reasons(self, roles):
        reasons = []
        missing = self.missing_drive_roles(roles)
        if missing:
            reasons.append('missing-harness-role: ' + ', '.join(missing))
        wired = [role for role in roles if role not in missing
                 and self.pin_for(role) not in self.harness.unconnected]
        if wired:
            reasons.append('gpio-not-declared-unconnected: ' + ', '.join(wired))
        if self.is_powered() or {'motor', 'servo', 'imu'}.intersection(self.equipment.tags):
            reasons.append('inventory must declare an unpowered, unloaded bench')
        return reasons

    def is_powered(self) -> bool:
        return self.equipment.driver_supply or self.equipment.motor


def _require_table(parent: dict, key: str, ctx: str) -> dict:
    value = parent.get(key)
    if not isinstance(value, dict):
        raise ValueError(f'{ctx}: expected [{key}] table')
    return value


def _require_nonempty_str(value: object, ctx: str) -> str:
    if not isinstance(value, str) or not value.strip():
        raise ValueError(f'{ctx}: expected non-empty string')
    return value.strip()


def _require_bool(value: object, ctx: str) -> bool:
    if not isinstance(value, bool):
        raise ValueError(f'{ctx}: expected boolean')
    return value


def _require_gpio(value: object, ctx: str) -> int:
    if isinstance(value, bool) or not isinstance(value, int) or not 0 <= value <= _MAX_GPIO:
        raise ValueError(f'{ctx}: expected GPIO integer 0..{_MAX_GPIO}')
    if value in RESERVED_GPIOS:
        raise ValueError(f'{ctx}: GPIO {value} is not a module pin of the S3 devkit (docs/boards/esp32s3_devkit.md)')
    return value


def _parse_port_spec(raw: object, default_role: str, ctx: str) -> PortSpec:
    if not isinstance(raw, dict):
        raise ValueError(f'{ctx}: expected port table')
    role = _require_nonempty_str(raw.get('role', default_role), f'{ctx}.role')
    usb_serial = raw.get('usb_serial')
    port = raw.get('port')
    if usb_serial is not None:
        usb_serial = _require_nonempty_str(usb_serial, f'{ctx}.usb_serial')
    if port is not None:
        port = _require_nonempty_str(port, f'{ctx}.port')
    if usb_serial is None and port is None:
        raise ValueError(f'{ctx}: supply usb_serial or port')
    return PortSpec(role=role, usb_serial=usb_serial, port=port)


def load_inventory(path: Path | str = DEFAULT_INVENTORY_PATH) -> Inventory:
    """Load and validate a bench inventory TOML file."""
    inv_path = Path(path)
    raw_bytes = inv_path.read_bytes()
    digest = hashlib.sha256(raw_bytes).hexdigest()
    try:
        data = tomllib.loads(raw_bytes.decode('utf-8'))
    except (UnicodeDecodeError, tomllib.TOMLDecodeError) as exc:
        raise ValueError(f'{inv_path}: invalid TOML: {exc}') from exc

    bench_tbl = _require_table(data, 'bench', str(inv_path))
    name = _require_nonempty_str(bench_tbl.get('name'), 'bench.name')

    boards_tbl = _require_table(data, 'boards', str(inv_path))
    main_tbl = _require_table(boards_tbl, 'main', 'boards')
    device_id = _require_nonempty_str(main_tbl.get('device_id'), 'boards.main.device_id')
    if not _DEVICE_ID_RE.match(device_id):
        raise ValueError('boards.main.device_id: expected 12 hex characters')
    device_id = device_id.lower()
    protocol = _parse_port_spec(main_tbl.get('protocol'), 'main', 'boards.main.protocol')
    console = (
        _parse_port_spec(main_tbl['console'], 'main-console', 'boards.main.console')
        if 'console' in main_tbl
        else None
    )
    main_board = MainBoard(device_id=device_id, protocol=protocol, console=console)

    aux_board = None
    if 'aux' in boards_tbl:
        aux_tbl = _require_table(boards_tbl, 'aux', 'boards')
        aux_console = _parse_port_spec(aux_tbl.get('console'), 'aux-console', 'boards.aux.console')
        images_raw = aux_tbl.get('images', [])
        if not isinstance(images_raw, list) or not all(isinstance(i, str) and i.strip() for i in images_raw):
            raise ValueError('boards.aux.images: expected list of non-empty strings')
        aux_board = AuxBoard(console=aux_console, images=tuple(i.strip() for i in images_raw))

    harness_tbl = _require_table(data, 'harness', str(inv_path))
    revision = _require_nonempty_str(harness_tbl.get('revision'), 'harness.revision')
    unconnected_raw = harness_tbl.get('unconnected', [])
    if not isinstance(unconnected_raw, list):
        raise ValueError('harness.unconnected: expected list of GPIO integers')
    unconnected = tuple(_require_gpio(pin, f'harness.unconnected[{idx}]') for idx, pin in enumerate(unconnected_raw))
    if len(set(unconnected)) != len(unconnected):
        raise ValueError('harness.unconnected: duplicate GPIO pin')

    roles_raw = harness_tbl.get('roles', {})
    if not isinstance(roles_raw, dict):
        raise ValueError('harness.roles: expected table of role = gpio')
    roles: dict[str, int] = {}
    seen_pins: dict[int, str] = {}
    for role_name, pin_raw in roles_raw.items():
        role = _require_nonempty_str(role_name, 'harness.roles key')
        pin = _require_gpio(pin_raw, f'harness.roles.{role}')
        if pin in seen_pins:
            raise ValueError(f'harness.roles: GPIO {pin} assigned to both {seen_pins[pin]!r} and {role!r}')
        seen_pins[pin] = role
        roles[role] = pin
    harness = Harness(revision=revision, unconnected=unconnected, roles=roles)

    equip_tbl = _require_table(data, 'equipment', str(inv_path))
    tags_raw = equip_tbl.get('tags')
    if not isinstance(tags_raw, list) or not all(isinstance(t, str) and t.strip() for t in tags_raw):
        raise ValueError('equipment.tags: expected list of tag strings')
    tags = tuple(dict.fromkeys(t.strip() for t in tags_raw))
    unknown = [tag for tag in tags if tag not in KNOWN_TAGS]
    if unknown:
        raise ValueError(f'equipment.tags: unknown tag(s): {", ".join(unknown)}')
    driver_supply = _require_bool(equip_tbl.get('driver_supply'), 'equipment.driver_supply')
    motor = _require_bool(equip_tbl.get('motor'), 'equipment.motor')
    equipment = Equipment(tags=tags, driver_supply=driver_supply, motor=motor)

    fixture_spec = None
    if 'fixture' in data:
        fix_tbl = _require_table(data, 'fixture', str(inv_path))
        usb_serial = fix_tbl.get('usb_serial')
        port = fix_tbl.get('port')
        if usb_serial is not None:
            usb_serial = _require_nonempty_str(usb_serial, 'fixture.usb_serial')
        if port is not None:
            port = _require_nonempty_str(port, 'fixture.port')
        if usb_serial is None and port is None:
            raise ValueError('fixture: supply usb_serial or port')
        fixture_spec = FixtureSpec(usb_serial=usb_serial, port=port)

    return Inventory(
        name=name,
        path=inv_path.resolve(),
        sha256=digest,
        main=main_board,
        aux=aux_board,
        harness=harness,
        equipment=equipment,
        fixture=fixture_spec,
    )
