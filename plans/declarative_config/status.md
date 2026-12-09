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
| DC1a | Config model, export, validate, plan (pure, `libdrivelink`) | in review | [#215](https://github.com/drivelinkorg/drivelink_v2/pull/215) | Local: `gen`, `native`, `host-win`, `host-linux`, `agent`, `ros` passed. Selected jobs left to CI. |
| DC1b | Apply, guards, rollback, verify, vdev tests | planned | | |
| DC2 | `rapidyaml`, `host/config_yaml`, JSON Schema, notices | planned | | |
| DC3 | `drivelink-cli config …`, integration tests, docs, bare-board check | planned | | |

**Next step after DC1a merges:** `DC1b`.

## Handoff to the next step

- `drivelink/config.hpp` on `drivelink::drivelink` exposes `planConfig`,
  `ConfigPlan::operations`, and the separate `ConfigDiff`. See `dc1a.md` for
  core v12 address reuse and the planner tests.
- Resolve symbolic `ConfigAddress` values from ADD replies, including loop
  IDs and `ConfigBinding` targets. Honor write phase, domain, actual loop,
  and negotiated payload limits when batching.
- Use vdev `--fail-writes-after N` for rollback and `--test-setting` for an
  extra `reboot_required` system parameter.

## Decision log

Design decisions are in [plan.md](plan.md#decisions-2026-11-25-user) and the
[2026-12-09 review](plan.md#decisions-2026-12-09-plan-review-user). Add rows only
for implementation decisions a later step needs.

| Date | Step | Decision | Why |
|---|---|---|---|
