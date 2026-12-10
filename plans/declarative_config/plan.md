# Declarative CLI configuration (issue 100)

Plan for [issue 100](https://github.com/drivelinkorg/drivelink_v2/issues/100): declare a
device's identity, system settings, loops, module instances, wiring, sources and
parameters in a YAML (or JSON) file, and reconcile, diff, validate or export it
from `drivelink-cli`. No wire protocol or firmware changes are needed (core v12).

Track step progress, PRs, and session handoffs in
[status.md](status.md).

## Why it fits the current design

DriveLink's firmware is already self-describing (`GET_TYPES`, `GET_ITEMS`, `GET_ENUM`,
`LIST_INSTANCES`, `GET` / `GET_PENDING`) and `libdrivelink`'s `DeviceModel` already
builds the complete typed tree of types, loops, instances, params, defaults, ranges,
enum names, `gpio` pins, `ref` wiring and `source` links from the device
(`DeviceSnapshot` in `drivelink/model.hpp`).

Rather than adding motor-specific syntax (`motors:`) that would break the generic-host
rule and require CLI updates for every new module type, the schema maps 1:1 onto the
device's discovered descriptors. Any current or future module (`actuator.pwm_dir`,
`actuator.servo_pwm`, `feedback.quadrature`, `controller.cascade_pid`, `imu.bno055`,
`fusion.mock`, mocks) works with zero module-specific host code and round-trips
cleanly between `export` and `apply`.

## Decisions (2026-11-25, user)

| Topic | Decision |
|---|---|
| Schema | Purely generic, descriptor-driven (`version`, `device`, `system`, `loops`, `instances`). No module-specific shorthand or host module table. |
| File format | YAML (with JSON accepted as a YAML 1.2 subset). |
| YAML dependency | Pinned MIT `rapidyaml` in a non-ROS static host library (`host/config_yaml`, with `COLCON_IGNORE`), so `libdrivelink` stays pure C++23 with zero YAML/JSON deps for colcon/ROS builds. |
| Layering | Pure C++23 config model, validator, planner/diff, applier and exporter live in `libdrivelink` so `drivelink-gui` can reuse them later; YAML/JSON I/O lives in `host/config_yaml` and command wiring/formatting in `drivelink-cli`. |
| Subcommands | `config export`, `config diff`, `config validate`, `config apply` (and `config schema`, 2026-12-09). |
| Dotted param names | Canonical flat descriptor names on `export` (`vel.kp`, `limits.loops`); `apply`/`diff`/`validate` accept both flat keys and nested maps (`vel: { kp: 0.4 }`). |
| Reconciliation | Authoritative on loops and instances by default (removes unlisted ones, requires full layout sections); `--patch` allows partial files (e.g. tuning-only or system-only overlays) without pruning unlisted entries. |
| Omitted params | Preserved on existing entries by default (protects tuned gains and IMU calibration). `--reset-defaults` resets omitted writable params in a supplied `system` section and on declared loops and instances. Patch entries inherited from the device keep their values. |
| Numeric range checks | Strict client-side validation against descriptor `[min, max]`; reject out-of-range values (exit 2) instead of letting the firmware silently clamp them. |
| Export defaults | Concise by default: emit non-default writable params plus all `gpio`, `ref`, `source` wiring and loop `rate_hz`/`realtime`; omit `device.id` for portability. Flags: `--all-params`, `--pending`, `--include-device-id`. |
| Safety guards & rollback | Refuse if Armed, in safe mode (`--allow-safe-mode` to override), if unsaved edits exist (`--discard-pending` to override; refined 2026-12-09), or on `device.id` mismatch (`--force-device` to override). Roll back automatically if anything fails before `SAVE`. |
| Commit & reboot | `config apply` runs `SAVE` automatically when changes were made (opt-out with `--no-save`). Never reboots unless `--reboot` is passed; `--reboot` sends `REBOOT` and exits (matching `drivelink-cli reboot`), with optional `--wait` to reconnect/poll until the device is back and verify all instances start `Running`. |

## Decisions (2026-12-09, plan review, user)

The review after the v12 / servo / guide merges from `main` settled:

| Topic | Decision |
|---|---|
| `link.*` settings | **Excluded from v1.** `export` omits `link.baud`, `link.tx_pin`, `link.rx_pin`; `validate`/`diff`/`apply` reject them under `system` (exit 2) with a hint to use `set` + `save` + `reboot` + `link-confirm`. Their trial/confirm flow and wire moves stay in the existing link workflow. GPIO checks still treat the running and pending link pins (and GPIO 43/44) as taken. |
| Planning baseline | Diff against the **pending view** (what `SAVE` writes and the next boot runs) for layout and `reboot_required` params, and against live values for live params. A device with changes saved but not rebooted (`pending_reboot` set, `nvs_dirty` clear) is allowed. |
| Unsaved edits guard | Refuse (exit 5) when `nvs_dirty` is set (unsaved staged edits or unsaved live edits) unless `--discard-pending`, which sends `DISCARD_PENDING` then `REVERT` before planning. Never silently persist someone else's unsaved edits. |
| Rollback scope | **All-or-nothing up to `SAVE`.** Any failure before `SAVE` completes (staging, layout ops, live writes, `SET_NAME`, a refused `SAVE`) rolls back with `DISCARD_PENDING` + `REVERT`. If the device was saved-not-rebooted, the rollback report warns that the earlier saved changes still boot from NVS and the pending view shows boot values until a reboot, so reboot before editing again. |
| Step split | `DC1` splits into `DC1a` (pure model/export/validate/plan) and `DC1b` (apply, guards, rollback, verify, vdev tests). Four PRs: `DC1a`, `DC1b`, `DC2`, `DC3`. |
| Post-apply verify | Reload and re-plan after apply and after `--reboot --wait`. After a live-only apply, require `Running` for instances that ran at the pre-write baseline or received a parameter write (PR #219 review decision). After reboot, check every configured instance. Residual changes or a failed running-state check exit 5. Report newly active diagnostics. |
| `config schema` | New subcommand: generate a JSON Schema (draft 2020-12) from the connected device's descriptors for editor autocompletion (VS Code YAML / `yaml-language-server`). |
| Not chosen | `diff --exit-code`, `export --exclude GLOB` (possible follow-ups). |

## Decisions (2026-12-10, DC3 reboot review, user)

- Reject `config apply --no-save --reboot` as a usage error (exit 2) before connecting. Rebooting would discard unsaved configuration.
- Refuse `config apply --reboot` before config writes if the connected device has a pending serial link change or active link trial (exit 5). Use the existing `set`, `save`, `reboot`, and `link-confirm` workflow for serial link changes.

## File format (`version: 1`)

```yaml
version: 1

device:
  name: differential_drive
  # id: 1cdbd446ff38  # optional 12-hex factory MAC guard

system:
  watchdog_ms: 200
  status.rate_hz: 10
  limits.loops: 4
  limits.instances: 16

loops:
  control:
    rate_hz: 1000
    realtime: true
    core: core_1
    priority: 20
  sensor:
    rate_hz: 100
    realtime: false

instances:
  left_motor:
    type: actuator.pwm_dir
    loop: control
    params:
      pwm_pin: 4
      dir_pin: 5
      pwm_freq_hz: 25000

  left_enc:
    type: feedback.quadrature
    loop: control
    params:
      pin_a: 6
      pin_b: 7
      counts_per_rev: 1200
      gear_ratio: 10

  left_ctrl:
    type: controller.cascade_pid
    loop: control
    params:
      actuator: left_motor       # ref -> instance label (null = unwired)
      feedback: left_enc
      mode: velocity
      vel.kp: 0.4
      vel.ki: 1.2

  imu:
    type: imu.bno055
    loop: sensor
    params:
      sda_pin: 8
      scl_pin: 9
```

### Schema rules

- **Top-level keys:** `version` (required, integer `1`), `device` (optional), `system` (optional), `loops` (required in full mode, optional in `--patch`), `instances` (required in full mode — may be `{}` — optional in `--patch`). Unknown top-level keys are rejected (exit 2).
- **`device`:**
  - `name`: string (0..16 UTF-8 bytes, no C0/C1 control chars; empty `""` clears the name; omitted leaves it unchanged).
  - `id`: optional 12 lowercase hex digits (factory MAC). If present, `apply`/`diff` refuse a device with a different id unless `--force-device` is given.
- **`system`:** map of writable system param names (type 0) to typed values. Nested maps are flattened with `.` (`limits: { loops: 4 }` ≡ `limits.loops: 4`). Rejects duplicate flattened keys, unknown names, read-only items, non-param items, and `link.*` (see the 2026-12-09 decisions).
- **`loops`:** map keyed by loop label (1..16 valid non-NUL UTF-8 bytes). Values are maps of writable `loop` (type `0x05`) params (`rate_hz`, `realtime`, `core`, `priority`, `stack_bytes`), supporting flat or nested keys. Empty map `{}` is valid (zero loops). A loop's instance id is its loop id, allocated by `ADD_INSTANCE` with loop `0xFF`.
- **`instances`:** map keyed by instance label (1..16 valid non-NUL UTF-8 bytes, unique across all loops and instances in the file). Each entry has:
  - `type`: required discovered module type name (e.g. `actuator.pwm_dir`; `system` and `loop` are rejected here).
  - `loop`: required label of a loop declared in `loops` (or existing on the device in `--patch` mode).
  - `params`: optional map of writable param names to values (flat or nested).
- **Value encoding (descriptor-driven):**
  - `bool`: YAML boolean (`true` / `false`).
  - `u8`, `u16`, `u32`, `i32`: exact integer within the C++ type range and descriptor `[min, max]` (rejects floats, strings, overflow, out-of-range).
  - `f32`: finite number within descriptor `[min, max]` (rejects NaN, Inf, out-of-range).
  - `enum`: discovered enum entry name string (exact match against `GET_ENUM`).
  - `gpio` (`ItemFlag::Gpio`): integer pin number or `null` (`kNoGpio` = `0xFF`, no pin).
  - `ref` (wiring param, `ItemDescriptor::ref` non-empty): target instance label string or `null` (`0`, unwired). Client-side validation checks the target exists, matches the required category (`defs::inCategory`), and runs in the same loop.
  - `source` (`ItemFlag::Source`): `<instance_label>.<signal_or_input_name>` string or `null` (`0`, disconnected). Labels and item names can both contain dots. Validation and export require a unique label/item match and report conflicts. Validation also checks that the item kind is `signal` or `input` and that its type matches the discovered source sample type.
- **Board-specific params.** Non-default `imu.bno055` `calibration.*` params and all pins are exported; they describe one sensor or board. The guide page says to delete them before reusing a file on another robot (omitted params are preserved on apply).

## Reconciliation, ordering, and safety

### Planning baseline
- **Layout** (loops, instances, labels, loop membership) is compared with the **pending view** (`DeviceSnapshot::pending`, which falls back to configured records when nothing is staged): what `SAVE` writes and the next boot runs.
- **`reboot_required` params** (system, loop and module) are compared with their pending values (`GET_PENDING`, `pending_system_params`).
- **Live params** are compared with their live values (`GET`).
- With changes saved but not rebooted, the pending view equals NVS, so planning stays correct and the usual "apply, edit, apply again, then reboot" flow works.

### Instance matching
- Matching between the file and the connected device is by **label** (consistent with `drivelink_hardware`).
- If the device already contains duplicate labels among loops or among instances, `diff`/`apply` fail loudly (exit 2) naming the duplicate labels so nothing is mis-matched.
- An existing instance whose **type** or **loop** changed cannot be mutated in place on the wire; the planner models it as a **replace** (remove old + add new, transferring preserved params only when type is unchanged and `--reset-defaults` is not set, or re-applying declared params).
- A label that disappears while another appears is a remove + add, never a rename (`SET_LABEL` is not used in v1); preserved params of the old label are lost. The docs say so.
- Changing a loop's `realtime` flag is a normal `reboot_required` param write on the existing loop instance (no remove/re-add needed).
- Core v12 can reuse a configured address for a pending add. Live writes to that
  address still target the configured record. Preflight refuses an add that
  needs such writes. Stage the layout with those live params at their defaults,
  reboot, then apply the live values.

### Preflight validation (before any wire write)
All checks run against the loaded `DeviceSnapshot` before writing the requested
configuration. With `--discard-pending`, check the file structure and explicit
descriptor values before the discard. Check inherited values and the effective
layout against the refreshed snapshot after the discard.
1. Schema, types, enum names, UTF-8 label/name lengths, and descriptor `[min, max]` bounds.
2. Module `loop_mask` compatibility (`realtime: required | forbidden | any`) against the target loop's effective `realtime` setting.
3. Wiring `ref` category and same-loop checks, plus cycle detection on both dependency (`ref`) and tick-order (`ItemFlag::RefTicksAfter`) graphs, plus same-loop `source` cycle detection.
4. GPIO uniqueness across all desired instances (no pin claimed twice), and no module pin equal to the running or pending `link.tx_pin` / `link.rx_pin` or GPIO 43/44. Board GPIO policy stays authoritative in firmware (`GpioNotAllowed` during staging).
5. Pending limits sanity (`loops.size() <= effective limits.loops`, `instances.size() <= effective limits.instances`), noting that RAM and board-specific GPIO policy are still authoritatively checked by the firmware during staging.
6. Device state guards on `apply` (from `GET_INFO` and a **fresh status frame**, since `arm_state` and `nvs_dirty` only travel in the status stream; both `diff` and `apply` allow two status periods plus 250 ms, capped at 1 s except for 1 Hz, which allows 1.25 s):
   - Refuse if `arm_state != Disarmed` (exit 5 — never auto-disarm).
   - Refuse if `safe_mode` unless `--allow-safe-mode` (exit 5).
   - Refuse if `nvs_dirty` (unsaved staged or live edits) unless `--discard-pending` (exit 5).
   - Refuse if a link trial is running (`link_trial_ms != 0`; exit 5): confirm or let it revert first.
   - Refuse if `device.id` is specified and differs from `info.device_id` unless `--force-device` (exit 2).
   - Through `drivelink-agent`: refuse (exit 5, `Busy/LeaseRequired`) when another client holds the lease and `--lease` was not given, **before** any write. `SET` is open to every client but layout ops, `DISCARD_PENDING`, `REVERT` and `SAVE` are exclusive, so a late refusal would leave staged edits that the rollback cannot discard.

### Deterministic execution order
The planner produces a typed, inspectable `ConfigPlan` (used by both `diff` and `apply`) split into ordered steps so firmware constraints hold at every intermediate op:

1. **Optional discard:** if `--discard-pending` and `nvs_dirty` is set, send `DISCARD_PENDING` then `REVERT`, reload the snapshot, and re-plan. If planning fails after cleanup, the earlier edits remain discarded and no changes from the file are applied. If `REVERT` returns `NoSavedConfig`, stop before applying or saving the file and report that live edits may remain.
2. **Raise `limits.*` (reboot-required system params that increase):** staged first so subsequent `ADD_INSTANCE` calls see the higher pending limits in the same session.
3. **Clear pins / break references & remove instances:**
   - Unwire refs/sources on kept instances that point to removed/replaced instances (so `REMOVE_INSTANCE` is never blocked by `Referenced`).
     Omitted links to pruned targets require an explicit new target or `null`.
   - Remove deleted/replaced module instances in reverse dependency order (dependents before dependencies; e.g., controllers before actuators/feedback, source consumers before producers).
     Clear source links on a removal cycle as needed before removing its members.
   - Remove deleted loops after all their module instances are removed.
   - Free pins on kept instances whose pin is being reassigned to another instance (set to `0xFF` first if a pin swap occurs between two kept instances).
4. **Add loops & stage loop params:** `ADD_INSTANCE` for new loops (loop `0xFF`; record the firmware-allocated loop IDs), then stage `reboot_required` loop params (`realtime`, `core`, `priority`, `stack_bytes`) and `rate_hz` for new loops.
5. **Add module instances:** `ADD_INSTANCE` for new/replaced module instances using resolved loop IDs, including loops added in step 4 (record allocated instance IDs).
6. **Stage `reboot_required` module params:** write pins, `ref` wiring (encoding `wiringRef(type, inst)` with newly allocated IDs), `source` links (encoding `sourceRef(type, inst, item)` with newly allocated IDs), and other `reboot_required` params in pending-domain batches (at most 64 entries per batch). Live params of newly added (pending-only) instances also go here, in the pending domain.
7. **Lower `limits.*` & other `reboot_required` system params:** staged after removals so lowered limits never collide with removed instances.
8. **Apply live params & device name:**
   - Live system params (config-task domain batch) and live loop `rate_hz` on existing loops.
   - Live module params on existing instances, grouped by actual running loop ID (per firmware's single-loop atomic batch rule; at most 64 per batch).
   - `SET_NAME` if `device.name` changed.
9. **Save:** unless `--no-save`, call `SAVE` if any mutation was performed.
10. **Reboot (optional):** only if `--reboot` was passed and reboot-required changes were staged; otherwise report `rebooted: false` with a note when only live changes were applied. With `--wait`, poll/reconnect (respecting `--wait-timeout-ms`), verify `device_id` matches, and run the post-apply verify.
11. **Verify:** reload the model and re-plan (see below).

### Failure & rollback behavior
- All staged layout and `reboot_required` operations (steps 2–7) run **before** live parameter writes (step 8), so the most likely refusals (`NotEnoughMemory`, `GpioNotAllowed`, capacity) happen before anything visible changes.
- **All-or-nothing up to `SAVE`:** if any operation in steps 2–9 is refused before `SAVE` completes, `apply` sends `DISCARD_PENDING` then `REVERT` and reports the original error, `result`, `detail`, and rollback status. Because `nvs_dirty` was clear at the start, this returns the device to its saved state.
  - `REVERT` answering `NoSavedConfig` (a device that was never saved): restore the recorded pre-apply live values and name that step 8 wrote, then report. Restore any accepted live writes that `REVERT` does not cover even when there is a saved configuration.
  - **Saved-not-rebooted device:** `DISCARD_PENDING` resets the pending view to the values loaded at boot while NVS keeps the earlier saved changes. The report warns that the next boot still runs those saved changes, that `config diff` compares with boot values until then, and that the user should reboot before editing again.
  - With `--no-save`, a failure still rolls back; a success leaves the changes unsaved (`nvs_dirty` set).
- A write timeout (`outcome_unknown`) is reported faithfully without blind retry or rollback, matching [host/CLAUDE.md](../../host/CLAUDE.md); the report names the step and says to re-run `config diff`.
- Through `drivelink-agent`: exclusive ops (`add`, `remove`, `discard`, `revert`, `setName`, `save`, `reboot`) use the existing `--device` / `--token` / `--lease` contract, checked in preflight (above). The lease survives the device's Boot after `--reboot`.

### Post-apply verify
After step 9 (or step 10 with `--wait`), reload the model (`refreshConfigAsync`, or a full reload after a reboot) and run `planConfig` again with the same options:
- Residual changes must be zero; any residual change is listed and exits 5.
- After reboot, every configured instance must be `Running`. For a live-only apply, require `Running` for each instance that was running or received a parameter write. Use the refreshed baseline after any discard. A failed running-state check exits 5. Before reboot, verify staged layout entries in the pending view.
- Diag entries active after the apply that were not active before are reported (warnings, not a failure). This catches cross-field module checks the descriptors cannot express, such as `actuator.servo_pwm` `min_pulse_us >= max_pulse_us`.

## CLI surface

```sh
drivelink-cli [GLOBAL_OPTS] config export [FILE] [--pending] [--all-params] [--include-device-id] [--schema URI]
drivelink-cli [GLOBAL_OPTS] config schema [FILE] [--patch]
drivelink-cli [GLOBAL_OPTS] config validate FILE [--patch]
drivelink-cli [GLOBAL_OPTS] config diff FILE [--patch] [--reset-defaults] [--force-device]
drivelink-cli [GLOBAL_OPTS] config apply FILE [--patch] [--reset-defaults] [--discard-pending]
                                              [--force-device] [--allow-safe-mode]
                                              [--no-save | --reboot [--wait [--wait-timeout-ms N]]]
```

- `config export [FILE]`: writes canonical YAML to `FILE` (or stdout if omitted; with `--json`, emits `{"ok":true,"data":{"yaml":...,"config":...}}`). `--schema URI` adds a first-line `# yaml-language-server: $schema=URI` comment so editors pick up a schema from `config schema`.
- `config schema [FILE]`: writes a JSON Schema (draft 2020-12) generated from the connected device's descriptors to `FILE` or stdout. It covers the canonical flat form `export` emits: top-level sections, system/loop param names, instance `type` names with per-type `params` (via `if`/`then` on `type`), integer/number types with `minimum`/`maximum`, enum names, `null` for pins/refs/sources, and label length. Nested param maps are still accepted by the CLI but an editor flags them as unknown keys. `--patch` relaxes the required sections. The schema is tied to the device's `descriptor_hash` (recorded in `$comment`); regenerate it after a firmware update.
- `config validate FILE`: connects to the device, loads descriptors, and validates the file without mutating anything. Prints errors with YAML path context (e.g. `instances.left_ctrl.params.vel.kp: value 5000 exceeds max 1000`) and exits 0 (valid) or 2 (invalid).
- `config diff FILE`: computes and prints the planned changes (device name, system params, loops added/removed/changed, instances added/removed/replaced/changed, whether `reboot_required` is true, and the guards `apply` would hit). Exit 0 even when diffs exist (with `--json` reporting `has_changes`, `reboot_required`, and structured change lists).
- `config apply FILE`: prints the summary of applied changes, whether `saved`, `pending_reboot`, and `rebooted` occurred, the verify result, and reminds the user to run `reboot` if `pending_reboot` is true and `--reboot` was not passed.
- Exit codes follow the CLI's existing ones: 2 usage/validation (including `device.id` mismatch and `link.*` keys), 3 connection, 4 timeout, 5 refusal (guards, device refusals, verify failure), 6 protocol.

## Implementation steps

Four PRs (`DC1a`, `DC1b`, `DC2`, `DC3`), one per step, in order, each targeting the
`declarative_config` integration branch (tracked in
[status.md](status.md)).

### Branches and PRs

- Integration branch: `declarative_config`. Each step branches from the latest
  `origin/declarative_config` (after `git fetch`; a local `declarative_config`
  may be stale), for example `dc1a-config-plan`, `dc1b-config-apply`,
  `dc2-config-yaml`, `dc3-cli-config`, and opens its PR **targeting
  `declarative_config`**.
- If `main` moves on, merge it into `declarative_config` in its own PR before the
  next step.
- After `DC1a`–`DC3` are merged and verified, one promotion PR merges
  `declarative_config` into `main`.

### Session protocol

Run one step per agent session, in order (`DC1a` → `DC1b` → `DC2` → `DC3`):

1. Read this plan, [status.md](status.md), and each `CLAUDE.md` along the paths
   you edit. The next step is the first one in `status.md` that is not `merged`;
   if it is `in review`, check its PR, then mark it `merged` or finish it first.
2. Start from a clean checkout of the latest `origin/declarative_config` and
   create the step branch from it.
3. **Plan the step before coding.** Survey the code the step touches and write
   a step plan at `plans/declarative_config/<step>.md` (for example `dc1a.md`):
   files and types to add or change, test cases, checks to run, and risks.
   - Where the step needs a critical decision, or this plan is unclear, out of
     date or conflicts with the code, first ask the user: each question with
     2–4 options and a recommended one with its reason. Write the plan only
     after the answers, and record them in the step plan (and in this plan if
     the design changed).
   - Get the user's approval of the step plan before implementing it.
4. Implement only that step's scope, following the step plan, and run its
   required checks
   ([docs/development.md](../../docs/development.md#checks-before-a-pr)) with zero
   warnings. Update the step plan if the implementation departs from it.
5. In the same PR, update `status.md`:
   - Set the step's state, PR link, and one line on checks run locally vs left to CI.
   - Replace the previous handoff notes with short notes for the **next** step:
     exact headers, types, CMake targets and files it builds on, and traps found.
     Drop notes no later step needs.
   - Add a decision-log row only for an implementation decision a later step needs.
   - If the design changed, update this plan, not `status.md`.
6. Commit the step plan with the step, open the PR targeting `declarative_config`,
   and merge once all CI jobs pass.

**Keep `status.md` short:** progress, the handoff for the next step, and the
decisions later steps need. No design text, no session narratives, no check
logs. Design lives in this plan.

### Resume prompt

Use this prompt to start every step's session:

```text
Resume the declarative config implementation (issue 100). Read
plans/declarative_config/plan.md and plans/declarative_config/status.md, then
follow the plan's "Session protocol": take the next step that is not merged and
branch from the latest origin/declarative_config. Before coding, write a plan
for that step (plans/declarative_config/<step>.md); if it needs a critical
decision or clarification, first ask me questions, each with options and your
recommendation, and get my approval of the step plan. Then implement only that
step, run its checks with zero warnings, update status.md (keep it short), and
open a PR targeting declarative_config. Ask me before any wire, safety or design
change the plan does not already settle, and before driving output pins on the
board.
```

### Baseline constraints (all steps)

- **No wire or firmware changes.** Core stays v12; `protocol/defs/` and
  `host/test/fixtures/cli-golden.json` do not change.
- **Keep `libdrivelink` dependency-free.** `host/libdrivelink` is built by colcon
  for the ROS 2 packages, and CI verifies installed consumers with JSON discovery
  disabled. YAML/JSON parsing and schema emission stay in `host/config_yaml`
  (with `COLCON_IGNORE`); only the CLI links it.
- **Notices parity (`DC2`).** Register `rapidyaml` (MIT) and each project its
  pinned release bundles (`c4core`, and `fast_float` / `debugbreak` if present)
  in both `host/notices/notices.json` and `gui/notices/notices.json`, add their
  license texts, and regenerate both `THIRD_PARTY_NOTICES.txt` files with
  `gen_notices.py --write`. Packages also ship the repo's Apache-2.0 `LICENSE`
  and `NOTICE`.
- **Release `-O3` warnings.** MinGW GCC 13.1 at `-O3` (`installer`) can flag
  warnings that `-O0` (`host-win`) does not; include `rapidyaml` headers as
  `SYSTEM` and check release builds.
- **Status-frame state.** `arm_state` and `nvs_dirty` only travel in the status
  stream; `pending_reboot` and safe mode are also in `GET_INFO` flags. Guards
  read a fresh status frame (up to 1.25 s at the minimum status rate).
- **Firmware quirk** (core.md, pending system settings). After `SAVE` then
  `DISCARD_PENDING`, `GET_PENDING` shows the boot values while NVS keeps the
  saved ones and `pending_reboot` stays set. Rollback in the saved-not-rebooted
  state warns instead of claiming the pending view is accurate.
- **Agent lease.** `SET` is open to every agent client, but `ADD`/`REMOVE`/
  `DISCARD_PENDING`/`REVERT`/`SAVE`/`SET_NAME`/`REBOOT` are exclusive. Check the
  holder before the first write. The lease survives a device Boot.
- **Bare-board check (`DC3`).** Follow [docs/bench.md](../../docs/bench.md): mock
  modules only (never drive real output pins without asking), verify
  `export`/`diff`/`apply`/`--reboot --wait`, restore the original layout and
  settings, and log the run in [hardware-log.md](../hardware-log.md), or record it
  as deferred in [hardware-checklist.md](../hardware-checklist.md).

### Step 1a (`DC1a`): Config model, export, validate and plan (pure)

- Add public header `host/libdrivelink/include/drivelink/config.hpp` and implementation `host/libdrivelink/src/config.cpp` (no YAML/JSON deps; pure C++23, no I/O).
- Types: `DeviceConfig`, `LoopConfig`, `InstanceConfig`, `ConfigValue` (typed scalar/enum/null/ref-label/source-label, with the YAML path it came from), `ConfigValidationIssue` (path + message), `ConfigPlan` (ordered steps and a structured diff), `ConfigOptions` (`patch`, `reset_defaults`, `force_device`, ...), `ConfigExportOptions`.
- Functions:
  - `exportConfig(const DeviceSnapshot &, const ConfigExportOptions &)`
  - `validateConfig(const DeviceSnapshot &, const DeviceConfig &, const ConfigOptions &)`
  - `planConfig(const DeviceSnapshot &, const DeviceConfig &, const ConfigOptions &)` using the pending-view baseline.
- Reuse `parseValue`/`decodeValue`/`valueBits` and the `defs.hpp` helpers (`wiringRef`, `sourceRef`, `inCategory`, `kNoGpio`); do not add a module table.
- Unit tests in `host/test/test_config.cpp` on synthetic snapshots: schema/value/range rejection (including `link.*`), `loop_mask`, ref/source categories and cycles, GPIO conflicts (including link pins), ordering (limit raise/lower, pin swaps, replaces, removals in reverse dependency order), `--patch`, `--reset-defaults`, pending-view baseline, export concise vs `--all-params` and export → plan = no changes.

**Done when** `host-win`, `host-linux`, `agent`, and `ros` pass with zero warnings, and installed `libdrivelink` consumers remain free of JSON/YAML dependencies.

### Step 1b (`DC1b`): Apply, guards, rollback and verify

- Add `applyConfig(Client &, const DeviceSnapshot &, const DeviceConfig &, const ConfigOptions &)` returning `ConfigApplyResult` (steps run, `saved`, `pending_reboot`, rollback status and warning, error with result/detail/outcome_unknown), plus a `verifyConfig(...)` helper (re-plan + instance states + new diag entries).
- Guards from a fresh status frame and `GET_INFO`; `--discard-pending` = `DISCARD_PENDING` + `REVERT`; all-or-nothing rollback up to `SAVE` (including the `NoSavedConfig` and saved-not-rebooted cases). Agent lease preflight lives in the CLI (DC3), but `applyConfig` takes an option to skip its own guards for tests.
- vdev tests (TCP, Linux PTY where cheap) in `host/test/`: full apply from factory layout, idempotent second plan, adding modules to a loop added in the same apply, pin swap, limit raise and lower, `--patch`, `--reset-defaults`, Armed / `nvs_dirty` / safe-mode / link-trial guards, mid-apply refusal rollback via vdev `--fail-writes-after N`, `NoSavedConfig` rollback, saved-not-rebooted apply and rollback warning, and verify catching a non-running instance.

**Done when** `host-win`, `host-linux`, `agent`, and `ros` pass with zero warnings and the vdev tests above pass on both OSes.

### Step 2 (`DC2`): Pinned `rapidyaml`, `host/config_yaml` serializer and schema

- Add `host/cmake/Yaml.cmake` fetching a version- and SHA256-pinned `rapidyaml` release (MIT), included as `SYSTEM` headers so third-party warnings never fail `-Wall -Wextra -Werror` on MinGW 13.1 (`-O0` and `-O3` release) or Linux GCC 15/13.
- Add `host/config_yaml/` (static library `drivelink_config_yaml`, with `COLCON_IGNORE` and `README.md`) converting between YAML/JSON text and `drivelink::DeviceConfig`:
  - Parse YAML 1.2 (including JSON) with clear line/column error messages and key-path context.
  - Accept anchors, bounded acyclic aliases, and explicit YAML 1.2 core tags in configuration files. Report unsupported tags and YAML 1.1 merge keys as input errors.
  - Flatten nested param maps (`vel: { kp: 0.4 }` → `vel.kp`) and reject duplicate flattened keys.
  - Emit clean, deterministic, human-readable YAML in canonical section/key order, with an optional `yaml-language-server` schema comment.
  - Generate the device JSON Schema from a `DeviceSnapshot` (pure; emitted as JSON through `rapidyaml`).
- Notices: register `rapidyaml` **and the projects it bundles** (`c4core`, and whichever of `fast_float` / `debugbreak` the pinned release ships) in `host/notices/notices.json` and `gui/notices/notices.json` with license texts, and regenerate both `THIRD_PARTY_NOTICES.txt` via `gen_notices.py --write`. Licenses must be compatible with the repo's Apache-2.0.
- Unit tests in `host/test/test_config_yaml.cpp`: YAML/JSON parsing, nested vs flat params, null handling, syntax errors with line/column, `export` → emit → parse round-trips, and schema output for a synthetic snapshot (valid JSON; spot-check enums, ranges and per-type params).

**Done when** `host-win`, `host-linux`, `deb`, and `installer` checks pass with zero warnings and notices verification succeeds.

### Step 3 (`DC3`): `drivelink-cli config` subcommands, integration tests, and docs

- Wire `config export | schema | validate | diff | apply` into `host/cli/src/main.cpp` and `host/cli/src/format.cpp` (readable text + `--json` envelopes; existing CLI golden/replay fixtures untouched). Link `drivelink_config_yaml` only into the CLI.
- Agent lease preflight (agent client list) before any write. `config apply` accepts `--lease` and takes the lease first. Read-only config commands reject `--lease` with exit 2.
- Implement `--reboot` and `--wait` (reconnect over serial, TCP or agent until the device is back, then verify).
- Integration tests in `host/test/` exercising:
  - Direct vdev (TCP and Linux PTY): `export` → edit → `validate` → `diff` → `apply --reboot --wait` → second `diff` shows zero changes.
  - Live-only update (no reboot required) vs layout + `limits.*` update (reboot required) vs `--patch` overlay vs `--reset-defaults`.
  - Error guards (Armed, unsaved edits + `--discard-pending`, `device.id` mismatch + `--force-device`, `link.*` rejection, out-of-range rejection, bad pin / rollback).
  - Through `drivelink-agent` (`--device`, `--token`, `--lease`, and refusal before any write when another client holds the lease).
  - `config schema` output is valid JSON and an exported file validates against it (Python `jsonschema` in the test harness, if available in CI images; otherwise a structural check).
- Update `host/cli/README.md`, `host/libdrivelink/README.md`, `guide/src/content/docs/reference/cli.mdx`, and add a guide page `guide/src/content/docs/pc/config.mdx` (registered in `guide/astro.config.mjs`) showing the declarative workflow end-to-end, the editor schema setup, board-specific params, and the `link.*` exclusion. Follow [guide/CLAUDE.md](../../guide/CLAUDE.md).
- Run a bare-board smoke check (mock modules / factory layout restoration per [docs/bench.md](../../docs/bench.md)) and record it in [hardware-log.md](../hardware-log.md), or as deferred in [hardware-checklist.md](../hardware-checklist.md).

**Done when** `python tools/validate.py quick`, `host-linux`, `agent`, `ros`, `deb`, `installer`, and `guide` pass with zero warnings, and the bare-board smoke check passes and restores the board cleanly (or is recorded as deferred).

## Not in this issue

- `link.*` serial-link settings (use `set` + `save` + `reboot` + `link-confirm`).
- Renames through `SET_LABEL`.
- `diff --exit-code` and `export --exclude GLOB` (considered 2026-12-09, not chosen; possible follow-ups).
- GUI import/export dialogs (will reuse `libdrivelink`'s config engine and `host/config_yaml` in a follow-up).
- Module-specific shorthand/macros (such as a `motors:` preset).
- Ad-hoc named references on existing low-level commands (`drivelink-cli get/set left_ctrl.vel.kp`).
- Offline validation without a connected device (descriptors live on the device; cached descriptor profiles could be added later).
- Wire protocol or firmware changes.
