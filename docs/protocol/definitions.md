# Definitions

`protocol/defs/` is the single source of the wire's names and numbers. One generator, `tools/gen/gen.py`, turns it into pure C++ headers for `protocol/` and into the generated docs. The generated files are checked in, and CI fails if they are stale.

| Source file | Defines | Generated |
|---|---|---|
| `registry.yaml` | MSG_TYPEs and stream channel ranges | `gen/registry.hpp`, [registry.md](registry.md) |
| `diag_codes.yaml` | diag sources and codes | `gen/diag_codes.hpp`, [diag-codes.md](diag-codes.md) |
| `system.yaml` | the system items (type `0x00`) | `gen/types.hpp`, `gen/type_system.hpp`, [types/system.md](types/system.md) |
| `<type>.yaml`, one per module type | the items a module type exposes | `gen/types.hpp`, `gen/type_<type>.hpp`, `types/<type>.md` |

The definitions include system, loop, motor, IMU, bus and aux link types, including four mock types and `bus.sim` (registered only by native builds). Native tests also generate separate fixture types.

The headers are in `protocol/include/drivelink/protocol/gen/`, namespace `drivelink::protocol::defs`. Never edit them by hand.

## Running the generator

```bash
python tools/gen/gen.py          # regenerate
python tools/gen/gen.py --check  # exit 1 if a generated file is stale (CI)
python -m unittest discover -s tools/gen/tests   # the generator's own tests
```

It needs Python 3 and PyYAML. `--check` compares with CRLF read as LF, and it also reports generated files that no definition produces any more (a removed type). A plain run rewrites stale files and deletes those.

Every validation error names the file and the item. The exit code is 2 for an invalid definition, 1 for a stale file under `--check`.

## registry.yaml

```yaml
system_type_id: 0x00
loop_type_id: 0x05
msg_types:
  - {name: diag_query, value: 0x23, direction: host_to_esp, description: "..."}
channel_ranges:
  - {name: cmd_groups, symbol: CmdGroup, first: 0xA0, last: 0xBF, direction: host_to_esp}
```

Rules:
- A MSG_TYPE value is unique, between `0x01` and `0xFE`, and falls in a class of [framing.md](framing.md). Names are unique and snake_case. The generated constant is `msg::k<PascalName>`.
- `direction` is `host_to_esp`, `esp_to_host` or `both`.
- A channel range lies inside the stream class (`0x80–0xBF`) and overlaps no other range.
- A range holds no MSG_TYPE entries, so every channel in it is usable: `k<symbol>ChannelCount` is `last - first + 1` (31 subscription channels, 32 command channels).
- `symbol` names the constants `k<symbol>ChannelFirst` and `k<symbol>ChannelCount`.
- `system_type_id` is `0x00`; `loop_type_id` is `0x05`, clear of the fixed diagnostic sources. Both are reserved. Other type ids are in their own files.

The header's `static_assert`s repeat the checks in C++: unique values, each value in its class range, ranges inside the stream class and clear of every entry.

## Module type files

One file per module type, named `<type>.yaml`. The shape follows the architecture plan:

```yaml
type: controller.cascade_pid
type_id: 0x20
description: Optional text.
realtime: required
items:
  - {id: 0x0001, kind: param,  name: actuator, type: u32, flags: [reboot_required], ref: actuator, ref_order: after}
  - {id: 0x0002, kind: param,  name: feedback, type: u32, flags: [reboot_required], ref: feedback}
  - {id: 0x0010, kind: param,  name: mode, type: enum, values: {open_loop: 0, velocity: 1}, default: open_loop}
  - {id: 0x0020, kind: param,  name: vel.kp, type: f32, unit: "1/(rad/s)", min: 0, max: 1000, default: 0}
  - {id: 0x0100, kind: signal, name: position, type: f32, unit: rad}
  - {id: 0x0200, kind: input,  name: velocity_sp, type: f32, min: -1000, max: 1000, testgen: true}
  - {id: 0x0300, kind: action, name: reset_integrators, runs_in: loop}
  - {id: 0x0400, name: old_item, retired: true}
```

### Source declarations (F4c)

```yaml
- {id: 0x0010, kind: source, name: left, type: i32, value_id: 0x0110, age_id: 0x0111}
```

This expands to a u32 param `left` (`reboot_required`, `Source` flag 0x80,
persisted), an i32 signal `left.value`, and a u32 microsecond
signal `left.age_us`. The param defaults to zero (disconnected). The target
is encoded as `type << 24 | instance << 16 | item_id`; it must name a signal
or input of the declared value type. See [core.md](core.md#sources-f4c).

Required keys: `id`, `kind`, `name`, `type`, `value_id`, `age_id`.
Optional keys: `description`, `unit` (on the value signal), and `values`
(required for enum value types). Source params always persist: their targets
take effect only after SAVE/reboot. A `persist` override is rejected.
All scalar and enum value types are supported. Source flags and signal names
are generated and cannot be overridden. Every expanded id, name and C++
constant participates in the normal collision checks, including retired ids.
The suffixes are always `.value` and `.age_us`. Sources are not allowed on
system, loop, actuator or controller types. Adding one to an actuator or
controller requires a user decision on safety.

### Type

- `type`: snake_case segments joined by dots. The file must be named `<type>.yaml`.
- `type_id`: `0x01–0xFE`, unique across types. `0x00` is the system.
- `realtime`: `required`, `forbidden` or `any` (see "Loop requirements" below).
- `emergency_stop` (optional, default `false`): `true` puts the type's
  instances on the core's emergency-stop list, so the watchdog, loop-stall and
  Shutdown paths call their `emergencyStop()`. Every `actuator.*` type is on it
  implicitly, and setting the key there is an error; so is setting it on the
  loop type. It is firmware-internal: it is not on the wire, and it enters the
  descriptor hash only where it is set. The type's generated page says so.

### Items

Ids are `u16` and unique within the type, retired ids included. Ids are never reused. The id blocks per kind (`0x00xx`, `0x01xx`, ...) are a readability convention only.

Names are snake_case segments joined by dots (`vel.kp`). They must be unique among the live items, and so must the constants made from them: `vel.kp` becomes `kVelKp`, so `vel_kp` would collide.

A retired item has only `id`, `name` and `retired: true`. It keeps its id in the YAML, the hash and the docs, and gets no descriptor.

| Key | Allowed on | Meaning |
|---|---|---|
| `kind` | all | `param`, `signal`, `input` or `action` |
| `type` | param, signal, input | `bool`, `u8`, `u16`, `u32`, `i32`, `f32` or `enum` (a u8 with named values) |
| `unit`, `description` | all | free text |
| `min`, `max` | numeric param, signal, input | limits, checked against the type's range; `min <= default <= max` |
| `default` | param | an enum default is a value name. An enum param needs one. Other params default to 0. |
| `values` | enum items | a mapping of name to `0–255`, unique values |
| `flags` | param | `reboot_required`, `read_only`, `locked_while_armed` |
| `persist` | param | `false` keeps the param out of NVS. Otherwise it persists, unless it is `read_only`. |
| `ref` | u32 param with `reboot_required` | the category of a wiring param, such as `actuator` (see "Wiring and pins" below) |
| `ref_order` | a `ref` param | `before` (default): the referenced instance ticks before this one. `after`: it ticks after this one (`ItemFlag::RefTicksAfter`) |
| `gpio` | u8 param with `reboot_required` | `true` marks a pin (`ItemFlag::Gpio`). It takes no `min`, `max` or `default`: the default is `0xFF`, no pin |
| `function` | `gpio` param (required) | the pin function it needs, a `hwcaps::PinFunction` name: `gpio_in`, `gpio_out`, `gpio_open_drain`, `motor_pwm`, `servo_pwm`, `encoder_a`, `encoder_b`, `i2c_sda`, `i2c_scl`, `spi_sclk`, `spi_mosi`, `spi_miso`, `spi_nss`, `spi_cs`, `uart_tx`, `uart_rx` |
| `group` | `gpio` param with a peripheral function (not `gpio_*`) | a snake_case name; the pins of one group (two or more, each function once except `spi_cs`, all of one peripheral: encoder, I2C, SPI, UART, motor PWM or servo PWM) share one peripheral unit, such as an encoder's A and B |
| `frequency` | u16 or u32 param with `reboot_required`, at most one per type | `true` marks the param that sets the type's PWM frequency; the type needs a `motor_pwm` or `servo_pwm` pin |
| `unit_of` | u8 param with `reboot_required`, not `gpio` | the group, or the ungrouped peripheral pin, whose peripheral unit this param names (`ItemFlag::HwUnit` 0x0200). It takes no `min`, `max` or `default`: the default is `0xFF`, no unit. Every group and every ungrouped peripheral pin (not `gpio_*`) needs exactly one |
| `sub_unit_of` | as `unit_of` | a `motor_pwm` or `servo_pwm` pin that has a unit: this param names the frequency timer serving it where the board's MCU has one (the S3's LEDC timer, D-70), and stays `0xFF` elsewhere |
| `testgen` | input | `true` lets a test signal drive it |
| `tune` | live numeric or enum param (not `reboot_required` or `read_only`) | `true` shows it on the GUI's Tune page (`ItemFlag::Tune` 0x0100): a gain, or the enum that selects which gains act. See [adding-a-module.md](../adding-a-module.md) for the grouping convention |
| `runs_in` | action (required) | `loop` or `paused` |
| `args`, `results` | action | up to 4 scalars each: `{name, type, unit}` with a scalar type (no enum) |
| `blob` | action | `none` (default), `in`, `out` or `both` |

Every param, signal and input value is a 4-byte slot. Larger data goes through actions.

### Wiring and pins

- **A wiring param** (`ref`) holds `type << 8 | instance` in the low 16 bits, with the upper 16 bits zero (`defs::wiringRef()`). `0` means unwired: layout validation allows it, and the module's `start()` decides whether it needs the ref. The value must name an existing instance whose type is in the category, which is the part of the type name before the dot (`actuator` holds `actuator.pwm_dir`; `defs::inCategory()`), in the same loop.
- **Creation** is always dependencies first. **The tick order** follows `ref_order`: with the default `before` the referenced instance ticks first; with `after` it ticks after the instance that holds the ref. A controller has `feedback` (before) and `actuator` (`ref_order: after`), so a loop ticks feedback, controller, actuator. Neither the ref graph nor the tick graph may have a cycle.
- **A pin param** (`gpio: true`) is a `u8` flagged `reboot_required`. `0xFF` (`defs::kNoGpio`) means no pin; it is the default and claims nothing. Any other value must be a pin the device allows, and no pin may be used twice on the device.
- **An aux pin param** (`aux_pin: true`) uses a `u8` with the same pin annotations and 0xFF for unset. It omits the wire `Gpio` flag so hosts keep the aux's pin numbering. All the annotated pins in that type belong to its `node` reference. DriveLink checks that node's pins and units against the board reported by HELLO.
- **A unit param** (`unit_of` or `sub_unit_of`) is a `u8` flagged `reboot_required` and `HwUnit`. It names the peripheral unit serving its pins, numbered as the board's MCU table names it: an S3 MCPWM operator, PCNT unit, LEDC channel or I2C port from 0, SPI2/SPI3 as 2/3; an STM32 timer, I2C or SPI by its number (TIM3 = 3). `0xFF` (`defs::kNoUnit`) means none; layout validation refuses a pin that needs its unit while the unit is unset (`UnitRequired`). The device never picks a unit (D-23, D-87).
- **Pin needs** (`function`, `group`, `unit_of`, `sub_unit_of`, `frequency`) say what each pin does, for the hardware checker and the host's pin planner (D-18, D-96). `tools/gen/gen.py` writes them into each type's `TypeDesc` (`pin_needs`, `frequency_param_id`) and to each type page's "Pin needs" table. They enter the descriptor hash but not the wire descriptors. Layout validation runs the `hwcaps` checker on them against the board ([boards](../boards/README.md)): pin flags, functions, groups, units and shared frequencies (see [core.md](core.md)).

## system.yaml

The system items: device-wide settings that the core owns, addressed as type `0x00`, instance 0. The file has the shape of a module type file, with three differences:

```yaml
type: system
type_id: 0x00
items:
  - {id: 0x0001, name: control.rate_hz, retired: true}
  - {id: 0x0002, name: sensor.rate_hz, retired: true}
  - {id: 0x0003, kind: param, name: status.rate_hz, type: u16, unit: Hz, min: 1, max: 100, default: 10}
```

- `type` is `system` and `type_id` is `0x00` (the registry's `system_type_id`). No module type may be named `system`.
- There is no `loops` key: the system type runs in no loop. The core applies its params on the config task (a loop rate change restarts that loop's timer), so `TypeDesc::loops` is 0.
- Items are params and signals only. Inputs and actions are rejected.
- A param may be `reboot_required`: it is staged with the layout and takes effect after SAVE and a reboot (see [core.md](core.md#pending-system-settings-v11)). The core binds no storage for it; `CoreConfig::configure_system` takes its value at boot.
- A `reboot_required` param must persist, so it takes neither `persist: false` nor `read_only`: otherwise SAVE would not write the staged value and the reboot would lose it.
- `gpio` and `ref` are rejected. Layout validation checks pins and references of layout entries only, and the system is not one.

Everything else follows the module type rules above: ids, names, value types, limits, flags. The file is optional for the generator (its test fixtures can leave it out); the firmware needs it. The items are listed in [types/system.md](types/system.md). It holds only the items in use. Every `limits.*` and `diag.*` setting lives here alone: no Kconfig option repeats its default or range.

## The descriptor format

`protocol/include/drivelink/protocol/defs.hpp` (hand-written) defines what the generated tables hold.

- Enums: `ItemKind`, `ValueType`, `ItemFlag` (bits `RebootRequired` 0x01, `Persist` 0x02, `ReadOnly` 0x04, `LockedWhileArmed` 0x08, `Testgen` 0x10, `Gpio` 0x20, `RefTicksAfter` 0x40, `Source` 0x80, `Tune` 0x0100, `HwUnit` 0x0200), `LoopClass` (bits `Realtime`, `NonRealtime`), `ActionPlacement` and `BlobDir`. Their numeric values are the describe protocol wire encoding.
- `ItemDesc`: `id`, `kind`, `type`, `flags`, `name`, `unit`, `description`, `min_bits`, `max_bits`, `default_bits`, `has_min`, `has_max`, `enum_values`, `ref`, `runs_in`, `args`, `results` and `blob`.
- `TypeDesc`: `name`, `type_id`, `loops` and `items`, and the firmware-internal `emergency_stop`, `pin_needs` and `frequency_param_id`.
- `PinNeed`: `param_id`, `function` (`PinFunction`, the `hwcaps::PinFunction` values), `group`, `unit_param_id` and `sub_unit_param_id` (`kNoParam` 0xFFFF for none).
- `findItem(type, id)`, `findType(table, type_id)`, `hasFlag`, `runsIn`, `f32Bits` and `f32FromBits`.
- Wiring and pins: `kNoGpio` (0xFF), `kNoUnit` (0xFF), `kUnwired` (0), `wiringRef(type, inst)`, `isWiringRef`, `wiringRefType`, `wiringRefInstance` and `inCategory(type_name, category)`.

`min_bits`, `max_bits` and `default_bits` are the raw slot bits, read according to `type`: a bool is 0 or 1, an unsigned integer is its value, an i32 is its two's complement, an f32 is its IEEE-754 bits and an enum is the value of the named entry. A limit that the YAML leaves out has its `has_*` flag false and its bits 0. The generator writes f32 values as hex bits taken from `struct.pack`, with the decimal in a comment.

For each type, `gen/type_<type with . replaced by _>.hpp` holds, in namespace `defs::<type with . replaced by _>`:
- `kTypeId` and one `uint16_t` id constant per live item (`defs::controller_cascade_pid::kVelKp`)
- `kItems` (the `ItemDesc` table) and `kDesc` (the `TypeDesc`)
- a `static_assert` that the ids in `kItems` are unique

`gen/types.hpp` holds `kTypeTable`, a table of pointers to every `kDesc`, sorted by type id, so the system type (`defs::system::kDesc`) comes first. It includes system, loop and the real/mock module types.

## The descriptor hash

`kDescriptorHash` is the generated CRC-32 of the complete definitions. The
generator also computes a common hash over the registry and diagnostic codes
and one hash per type over its normalized definition, including pin needs.
All three use canonical JSON with sorted keys, defaults filled in, and no
whitespace. Comments and YAML key order have no effect. Items and enum values
keep their YAML order.

GET_INFO uses the common hash as the starting CRC and folds in each type
in ascending ID order. The types are the running registry plus system and
loop, exactly as in Describe. Each entry contributes its ID byte, generated
type hash (LE u32) and an override flag byte. A live descriptor override
also contributes its advertised fields and enum values.

`GET_INFO` (F3b) reports the hash, so the host can tell that the firmware's definitions changed.

## F3b wire metadata

`registry.yaml` also defines `wire_enums`: PascalCase enum names mapping
PascalCase entries to unique integers 0..254. These are generated into
registry.hpp and included in the descriptor hash. Diagnostic codes carry
optional boolean blocks_arm/disarms (default false) and generated names.
Module diagnostic sources referenced by codes are resolved from the module
YAML namespace and type_id; reserved and retired sources remain explicit.

The generator checks complete core descriptor response sizes, including
headers/page metadata and UTF-8 byte lengths, against 1024 bytes. It emits
kDescriptorMinPayload (at least 128); an IDF static assertion rejects a smaller
build cap. Descriptor strings and records are never silently shortened.

## Loop requirements (F3d)

Module types declare `realtime: required | forbidden | any`; the old `loops`
key is rejected. Generated loop-mask bits remain 0x01 (real-time) and 0x02
(other loops). `loop.yaml` is a built-in type reserved by loop_type_id; it omits
realtime because its instances run in no loop. Its settings and signals are
ordinary discovered items. The factory layout assigns per-instance defaults.


F4b diagnostic definitions also accept `kind: latched`: an argument-free
active condition for DIAG_RAISE, cleared on recovery. Its generated `clears`
metadata is true. `arg0`/`arg1` are forbidden. `blocks_arm` and `disarms` are
boolean code metadata; their runtime behavior is specified in [diag.md](diag.md).
