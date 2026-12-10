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
| DC2 | `rapidyaml`, `host/config_yaml`, JSON Schema, notices | merged | [#217](https://github.com/drivelinkorg/drivelink_v2/pull/217) | Local and selected CI passed. |
| DC3 | `drivelink-cli config …`, integration tests, docs, bare-board check | merged | [#218](https://github.com/drivelinkorg/drivelink_v2/pull/218) | Local `gen`, `native`, `host-win`, `host-linux`, `agent`, `ros`, `deb`, `installer`, `guide` and COM3 mock smoke passed. Selected CI passed. |

**Handoff:** [Promotion PR #219](https://github.com/drivelinkorg/drivelink_v2/pull/219)
is open from `declarative_config` to `main`. Check the latest PR head's selected CI
before merging. See the [COM3 smoke result](../hardware-log.md) and the
[CLI workflow](../../host/cli/README.md#declarative-configuration).
