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
| DC1a | Config model, export, validate, plan (pure, `libdrivelink`) | planned | | |
| DC1b | Apply, guards, rollback, verify, vdev tests | planned | | |
| DC2 | `rapidyaml`, `host/config_yaml`, JSON Schema, notices | planned | | |
| DC3 | `drivelink-cli config …`, integration tests, docs, bare-board check | planned | | |

**Next step:** `DC1a`.

## Handoff to the next step

- Branch from `origin/declarative_config` after `git fetch`; the local
  `declarative_config` branch was 138 commits behind on 2026-12-09.
- Reuse `parseValue`/`decodeValue`/`valueBits` (`drivelink/types.hpp`) and the
  `defs.hpp` helpers (`wiringRef`, `sourceRef`, `inCategory`, `kNoGpio`,
  `ItemFlag::RefTicksAfter`). Loops are type `0x05` instances whose instance id
  is the loop id.
- vdev has `--fail-writes-after N` (rollback tests, DC1b) and `--test-setting`
  (an extra `reboot_required` system param).

## Decision log

Design decisions are in [plan.md](plan.md#decisions-2026-11-25-user) and the
[2026-12-09 review](plan.md#decisions-2026-12-09-plan-review-user). Add rows only
for implementation decisions a later step needs.

| Date | Step | Decision | Why |
|---|---|---|---|
