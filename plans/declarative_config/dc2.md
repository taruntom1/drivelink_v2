# DC2 — YAML configuration and editor schema

DC2 gives the CLI a library for reading and writing configuration files and generating an editor schema from the connected device's descriptors. The CLI commands and bench check are scheduled for DC3. The base is `origin/declarative_config` at `0362ad3`, which includes DC1b.

Approved in the implementation chat.

## File handling

- Add a static `drivelink_config_yaml` target under `host/config_yaml/` with `COLCON_IGNORE` and a README. Expose `drivelink/config_yaml.hpp` with text-to-`DeviceConfig` parsing, YAML and JSON serialization, and JSON Schema generation. Use `ConfigIssues` for errors, with source line and column when available. The new target uses `drivelink::drivelink` and keeps rapidyaml types private.
- Read one YAML 1.2 configuration mapping, including the equivalent JSON object. Check the shape and required entry fields before conversion. Preserve the difference between an omitted section and `{}`, so the existing model can enforce full or patch mode. Preserve each `ConfigValue`'s input path, flatten nested parameter maps, and reject duplicate keys at every level, including collisions after flattening or alias expansion.
- The user approved anchors, bounded acyclic aliases, and explicit YAML 1.2 core tags. Resolve aliases within the document and check cycles, depth, and expansion size before copying values. Report unresolved aliases, unsupported tags, and YAML 1.1 merge keys at their source location. A scalar such as `!!str true` stays a string. The existing validator interprets enum, ref, source, and GPIO values using the device descriptors.
- Keep scalar types through round trips, including exact signed or unsigned integers, finite doubles, booleans, null, and strings. Quote strings and keys where necessary to preserve their text. Emit sections and flat parameter keys in canonical order. YAML supports the optional first-line `yaml-language-server` schema URI. JSON serialization supplies the structured `config` value for the DC3 export envelope.

## Editor schema

- Generate JSON Schema draft 2020-12 from `DeviceSnapshot` through rapidyaml. Include the descriptor hash in `$comment`. Require `version`, `loops`, and `instances` in full mode. Patch mode requires `version` and permits overlays that omit layout sections.
- Describe writable system and loop parameters and available module types. Use `if` and `then` on instance `type` to select that type's parameters. Include numeric bounds, enums, nullable GPIO/ref/source values, and label lengths. Exclude `link.*` and expose the canonical flat parameter names in the schema.
- Document where the CLI validator provides the final answer. JSON Schema counts characters and treats `1.0` as an integer, so the runtime still checks UTF-8 byte counts and integer input syntax. The runtime also checks target labels, pin conflicts, and wiring across entries.

## Build and distribution

- Add `host/cmake/Yaml.cmake` to fetch the official rapidyaml v0.16.0 single-header release pinned by SHA256. Keep upstream sources intact, compile the dependency statically, and expose its headers as `SYSTEM`. Use the host superbuild to compile the new library in Debug and Release. Its callers in DC2 are the tests. DC3 links it into the CLI.
- Include the pin in the validation dependency cache key and the source directory in the relevant check fingerprints. Keep colcon and the installed `libdrivelink` consumer free of the new dependency. Update `host/README.md` and document the new component's API and supported syntax in `host/config_yaml/README.md`.
- Register rapidyaml and all bundled projects in `host/notices/notices.json` and `host/gui/notices/notices.json`. Check the pinned artifact for c4core, fast_float, and debugbreak and use the matching upstream license texts. Regenerate both notices with `gen_notices.py --write`.

## Checks and handoff

- Add `host/test/test_config_yaml.cpp` to CTest. Cover YAML and JSON inputs, missing versus empty sections, nested and flat parameters, shape and syntax errors with locations, duplicate keys, exact scalar types, and nulls. Cover map and scalar aliases, explicit tags, unresolved and cyclic aliases, and expansion limits.
- Use synthetic snapshots to check `exportConfig` → serialize → parse → `planConfig` yields no changes. Check canonical output and the schema comment. Parse the generated schema as JSON and check descriptor hash, full and patch requirements, nullable fields, integer and float bounds, enums, and per-type parameter lists.
- Run `python tools/validate.py --only gen native host-win host-linux deb installer` and `git diff --check`. Require zero build warnings, including Qt MinGW 13.1 Release and the Linux Release package build. The `gen` check verifies both notices. Record what ran locally and identify any check that needs a CI environment.
- Mark DC1b merged in `status.md`. Record DC2's PR and validation in the same file and leave a short DC3 handoff with the public header, CMake target and entry points. Open the DC2 PR targeting `declarative_config`.
