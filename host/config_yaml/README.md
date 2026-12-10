# DriveLink configuration files

The superbuild target `drivelink_config_yaml` reads and writes declarative
device configuration and generates editor schemas. Consumers include
`drivelink/config_yaml.hpp`. The API accepts text and values in memory and
leaves file access and device communication to the caller.

| Function | Result |
|---|---|
| `parseConfigYaml(text)` | A `DeviceConfig` from one YAML 1.2 mapping or a JSON object, or a configuration issue with a path and a source position when available. |
| `emitConfigYaml(config, schema_uri)` | Canonical YAML with flat parameter keys and an optional first-line `yaml-language-server` schema comment. |
| `emitConfigJson(config)` | The structured configuration as JSON text. |
| `emitConfigSchema(snapshot, patch)` | A JSON Schema draft 2020-12 document tied to the snapshot's descriptor hash. |

Nested parameter maps flatten to descriptor names such as `vel.kp`. The reader
reports duplicate keys and flattened name collisions. Quoted scalars stay
strings unless an explicit YAML 1.2 core tag supplies their type. Empty sections
stay distinct from omitted sections. Use `validateConfig` or `planConfig` to
check descriptors and apply the full or patch rules after parsing.

Anchors and acyclic aliases can share scalars and mappings. Files can nest up to
64 levels below the root. When aliases are present, the expanded document may
visit at most 65,536 scalar or container slots and carry at most 8 MiB of
scalar text. Unknown tags and YAML 1.1 merge keys produce input errors.

The editor schema describes the canonical flat form and the type of each
parameter. Regenerate it when the descriptor hash changes. Run config
validation for exact integer input syntax, UTF-8 byte limits, pin conflicts and
wiring across entries.

The host superbuild fetches a SHA256-pinned static rapidyaml bundle. Colcon
continues to build `libdrivelink` independently of this target.
