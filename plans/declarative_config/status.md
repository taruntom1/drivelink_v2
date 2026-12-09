# Declarative config status (issue 100)

Progress and handoff notes only. The design, branch rules, session protocol and
constraints are in [plan.md](plan.md). **Keep this file short:** step states,
the handoff for the next step, and decisions later steps need; replace handoff
notes once the next step has used them.

## Steps

Integration branch `declarative_config`, synced with `main` at `22eb594` (core v12).
States: `planned`, `in progress`, `waiting on hardware`, `in review`, `merged`.

| Step | Scope | State | PR | Checks (local / CI) |
|---|---|---|---|---|
| DC1a | Config model, export, validate, plan (pure, `libdrivelink`) | merged | [#215](https://github.com/drivelinkorg/drivelink_v2/pull/215) | Local and selected CI passed. |
| DC1b | Apply, guards, rollback, verify, vdev tests | merged | [#216](https://github.com/drivelinkorg/drivelink_v2/pull/216) | Local and selected CI passed. |
| DC2 | `rapidyaml`, `host/config_yaml`, JSON Schema, notices | in review | [#217](https://github.com/drivelinkorg/drivelink_v2/pull/217) | Local `gen`, `native`, `host-win`, `host-linux`, `deb`, `installer` passed. Selected CI pending. |
| DC3 | `drivelink-cli config …`, integration tests, docs, bare-board check | planned | | |

**Next step after DC2 merges:** `DC3`.

## Handoff to the next step

- Link `drivelink_config_yaml` into the CLI. `drivelink/config_yaml.hpp` exposes
  `parseConfigYaml`, `emitConfigYaml`, `emitConfigJson`, and `emitConfigSchema`.
  Use the JSON result as the structured `config` field in the export envelope.
- Use `drivelink/config.hpp` for export, reconciliation, apply, and verify.
  The CLI owns agent lease preflight and reboot or reconnect.

## Decision log

Design decisions are in [plan.md](plan.md#decisions-2026-11-25-user) and the
[2026-12-09 review](plan.md#decisions-2026-12-09-plan-review-user). Add rows only
for implementation decisions a later step needs.

| Date | Step | Decision | Why |
|---|---|---|---|
