# Auxiliary controller — Implementation plan

How the [design](design.md) gets built: a Phase 0 for CI, then twelve phases,
each one PR (or one PR per sub-phase) into the `aux_controller` feature
branch, then one promote PR into `main`. Progress and notes for later phases live in
[status.md](status.md).

This file gives each phase its **scope** only. The detailed plan of a phase is
made when the phase starts (see the workflow below) and recorded in that
phase's section here, in the phase's own PR.

**Promoted early, 2026-12-10.** `aux_controller` was promoted into `main`
after Phase 8 and retired (user decision; see [status.md](status.md#notes-for-later-phases)).
From Phase 9 on, read "the `aux_controller` feature branch" below as `main`:
a phase branches `aux_controller-phase-<N>` from `main` and opens its PR into
`main`, with no sync PR first.

Replanned 2026-12-02 for the transport-agnostic design (SPI and I2C together)
and closed-loop aux motors. The PR #150 review decisions (2026-12-03) are in
the scopes below and in the [design](design.md).

---

## Workflow

1. **Start.** Branch `aux_controller-phase-<N>` from the latest `main`
   (until the 2026-12-10 promote: from `aux_controller`, after a sync PR
   merging `main` into it). The `aux-phase` skill runs this workflow:
   [`.claude/skills/aux-phase/SKILL.md`](../../.claude/skills/aux-phase/SKILL.md)
   for Claude Code, with `.agents/skills/aux-phase/SKILL.md` a short stub
   that points Codex and Antigravity to it (a symlink would arrive as a text
   file on Windows clones, where `core.symlinks` is off). `/aux-phase` takes the next phase,
   `/aux-phase 3b` a given one. Read [status.md](status.md) (its notes for this phase
   first, and the READMEs its handoff notes link), the [design](design.md),
   this phase's scope, and every `CLAUDE.md` on the paths the phase touches.
   A phase or sub-phase that needs an earlier one's code starts only after
   that one is merged into `aux_controller` (see Continuity below).
2. **Plan with the user.** Before any code, make the phase's **detailed
   implementation plan, tests included**, by discussing it with the user: a
   few questions at a time, each with options and a recommendation first.
   Record the agreed plan under the phase's section below: files, the ordered
   steps as a **checklist**, the tests for each step, the validation gate, the
   bench checks and the exit criteria.
   - **Splitting.** The planning step estimates the phase's size and decides
     how to split it. A phase over about **4000 changed lines** (code, tests
     and docs; generated outputs not counted) splits into sub-phases `<N>a`,
     `<N>b`, … with the user. Each sub-phase has its own scope, tests, gate
     and exit criteria, its own branch `aux_controller-phase-<N><x>` and its
     own PR into `aux_controller`, and its own row in [status.md](status.md).
     The first sub-phase's PR carries the phase plan. A smaller phase is one
     PR, built in the plan's ordered steps.
3. **Build.** Implement the plan step by step. Tests land with the code they
   test: pure logic gets native tests, and the transport conformance suite
   grows with the code it covers. New components get a README that states
   their interface and rules; affected READMEs and `docs/` are updated in the
   same PR. The commit that finishes a step ticks it in the checklist and
   updates the section's `Next:` line.
4. **Check.** Run the phase's local gate (see Validation and CI) with zero
   warnings, and its bench checks. Bench work follows
   [docs/bench.md](../../docs/bench.md); ask before driving output pins.
   Missing hardware makes a check deferred, recorded in the
   [hardware checklist](../hardware-checklist.md) and assigned to a later
   phase or an equipment-dependent follow-up. Each bench phase's gate names
   which checks must pass before its PR. Actual runs go in the
   [hardware log](../hardware-log.md).
5. **Close.** Update [status.md](status.md): the phase state, its **handoff
   note**, and notes for later phases (findings, measurements, deviations from
   the design). Open a PR into `main` naming what ran locally and what is
   left to CI. Stop and wait for the user before starting the next
   phase.

Design changes found along the way are made in [design.md](design.md) in the
same PR and noted in the status file. Wire-protocol and safety-rule changes are
asked about first (root `CLAUDE.md`).

## Continuity

How work carries across sessions, steps, sub-phases and phases. Everything
lives in the repo and travels with the phase's PR.

- **Inside a phase.** The phase's section holds its plan steps as a checklist
  and, at the top, one `Next:` line: the next step, and anything left half
  done. The commit that finishes a step ticks it and updates `Next:`. A
  session that stops mid-step commits its work in progress and says so in
  `Next:`. A new session reads the section, checks it against the branch's
  commits, and continues from `Next:`.
- **Between sub-phases and phases.** One that needs an earlier one's code
  waits until that one is merged into `main`; it is never stacked on an open
  branch. One that doesn't may start from `main` as it is.
- **Handoff.** Interfaces and their rules live in the README of the component
  that owns them (the link library, the transport and HAL interfaces, the bus
  API, the shared libraries). Each phase's closing status note adds a short
  handoff: what later phases can now use, with links to those READMEs, known
  limits, and deviations from the design. A phase reads the handoff notes and
  READMEs it builds on before planning.
- **Later scopes.** When a phase changes something a later phase's scope
  assumes (a spike finding, a moved responsibility, deferred work), it edits
  that later scope here, and [design.md](design.md) if the design changed, in
  its own PR, and its status note names the phases it changed. Deferred work
  always moves into a named later phase, never only into a note.
- **Bench state.** Deferred bench checks live in the
  [hardware checklist](../hardware-checklist.md) with their pass criteria,
  and actual runs in the [hardware log](../hardware-log.md); the phase that
  can next run a deferred check picks it up in its plan.

## Validation and CI

- **CI on phase PRs: path-filtered, temporarily.** Phase 0 adds a first
  `changes` job to `.github/workflows/ci.yml` that runs
  `tools/validate.py --affected <base-sha>`: it maps the PR's changed files to
  checks through the scoped inputs validate.py already uses for its local
  skipping, and the other jobs run only when one of their checks is affected.
  The filter applies **only to PRs whose base is `aux_controller`**; PRs into
  `main`, pushes and tags run every job as before. A job whose own steps run
  files outside its checks lists them as its `inputs` in `CI_JOBS` (the
  installed-package smoke scripts of `linux-install`). Skipped jobs report as
  skipped, which GitHub treats as passing; every job that runs must pass.
- **CI on `aux_controller` itself.** Pushes to `aux_controller` run every
  job, so each merged phase gets a full run and breakage between phases shows
  up at once, not at the promote PR (added after the PR #150 review). The
  promote PR removes the filter, this push trigger, the validate.py mode and
  their notes.
- **Gate before a phase PR** (CI is the gate since 2026-12-10; see the
  repo rule and [checks before a PR](../../docs/development.md#checks-before-a-pr)).
  Locally, iterate with the rows of the
  [checks before a PR](../../docs/development.md#checks-before-a-pr) table for
  the areas the PR touches, zero warnings, plus the phase's bench checks. The
  table gains aux rows as the checks appear:

  | What changes | Local checks besides `gen` and `native` |
  |---|---|
  | `aux_controller/common/`, `aux_controller/bootloader/`, the aux link in `protocol/` | `aux-native` (plus the `protocol/` row for `protocol/`) |
  | `aux_controller/targets/esp32s3/` | `aux-s3` |
  | `aux_controller/targets/stm32f411/`, its toolchain or `vendor/` sources | `aux-f411` |

  Run `quick` before pushing, and the phase's bench checks. Whatever the PC
  can't run is left to CI and named in the PR. A phase that adds or changes
  a check or a toolchain (9 and 10: Phase 10 changes the `aux-f411` build and
  `tools/version.py`) runs that check once locally on Windows and labels its
  PR `ci:full`, which runs every CI job on both architectures. Phases 0, 4
  and 6 and the promote ran a local `full` under the earlier rule.
- **Aux checks.** Each is added by the phase that first needs it, with its
  scoped inputs (so `--affected` picks it) and its CI job, listed in
  validate.py's `CI_JOBS` table (a new job also gets the `changes` gate;
  `tools/tests` fails when the table and `ci.yml` disagree). Every aux
  check's inputs include `protocol/` and the shared libraries it builds from
  `firmware/components/` (`pid` and the Phase 3 `cascade` and
  `velocity_estimator` libraries), so a change there selects the aux builds:
  - `aux-native` (Phase 4): its own CMake project for
    `aux_controller/test/native/`, the same compilers as `native`, part of
    `quick`, run in CI's gen/native Ubuntu job;
  - `aux-s3` (Phase 6): `idf.py build` of the S3 target, zero warnings, its
    own job in the `espressif/idf:v5.5.2` container like `fw`;
  - `aux-f411` (Phase 9): a pinned Arm GNU Toolchain release, checksum
    verified (a `tools/setup_linux.sh` profile for Linux and CI, a
    version-checked install on Windows), and ST's LL drivers and CMSIS for the
    F411 pinned under `vendor/`, untouched, with a notices entry.
- **Host tests.** The vdev aux cases are CTest cases in the host suite, so
  `host-win` and `host-linux` run them; the agent's integration tests and the
  `ros` check gain an aux case where they already exercise vdev.
- **Bench.** Phases 2, 8, 9 and 11 require their own bench checks before
  the PR. Phase 7 requires its two-devkit gate, and Phase 12 requires its
  third-board fixture gate. In the other phases, record a check that needs
  unavailable hardware with its pass criteria and assign it to a named
  later phase or equipment-dependent follow-up. Phase 7 is the first
  bring-up with DriveLink and an aux.
- **Spike code.** Code placed like `firmware/test/uart_comm` falls outside
  every check's inputs (`firmware/test` is excluded from the firmware app
  checks), so CI won't build it: Phase 2 either adds a check for the code it
  keeps or names its by-hand builds in the PR.
- **Following `main`.** At the start of a phase, when `main` has moved, a sync
  PR merges `main` into `aux_controller` (a merge, never a rebase of the
  shared branch). Its CI runs what `--affected` picks for main's changes, so
  conflicts and breakage are fixed there, not in phase work.

Each phase's **Gate** below names its local checks; its plan fixes the final
list.

---

## Hardware on hand

Two ESP32-S3 devkits, an STM32F411 board, and a DC motor with a quadrature
encoder. No logic analyzer: bench timing is measured in firmware (timestamps,
counters, a GPIO toggled per exchange where a scope is not needed).

---

## Phases

### Phase 0 — Path-filtered CI for aux PRs

- **Scope:** the temporary CI filter of Validation and CI:
  - a `--affected <base-sha>` mode in `tools/validate.py` that lists the
    checks whose scoped inputs the changes since that commit touch (a change
    to validate.py itself or to the workflow selects every check), with tests
    in `tools/tests`;
  - a first `changes` job in `.github/workflows/ci.yml` that, for PRs whose
    base is `aux_controller`, runs it and gives each job a run or skip flag;
    every other event runs everything;
  - a note in [docs/development.md](../../docs/development.md) (CI and checks
    before a PR) and in the root `CLAUDE.md` CI rule that the filter exists
    for `aux_controller` PRs until the promote PR removes it.
- **Tests:** `tools/tests` cases for the mapping (docs-only, plans-only,
  firmware, protocol, host, workflow changes); the PR's own CI shows the
  filter at work on a PR into `aux_controller`.
- **Gate:** `python tools/validate.py full` (a CI and validate.py change).

Next: Phase 0 is done (in review). Deviation from the plan: the local gate left the
three Docker checks to CI (Docker not running), and the aux checks and
Promote scopes now name `CI_JOBS`.

**Decisions (2026-12-02):**

- The check-to-job map lives in `tools/validate.py` as a `CI_JOBS` table
  (job id, its checks, the jobs it `needs`). A selected job pulls in every
  job it needs, transitively, so artifact consumers (guide-preview,
  apt-repo, apt-install, linux-install) never run without their producers.
  A test parses `ci.yml` and fails when the table and the workflow drift.
- A matrix job runs whole when any of its checks is selected (the firmware
  job's fw, fw-nolog and fw-hil-app).
- Changed files are `git diff --name-only <rev>...HEAD` (committed changes
  since the merge base). If git fails, every check is selected and a CI
  warning is printed (fail open). No revision also selects everything.
- Plans-only and skill-only PRs run only the `changes` job: the existing
  scoped inputs leave `plans/`, `.claude/` and `.agents/` out of every check.

**Plan:**

- `tools/validate.py`: `CI_JOBS`; `affected(rev)` runs one `git diff` per
  check with the fingerprint's pathspecs (inputs, minus `NOT_CODE`, minus
  docs unless `reads_docs`); a change under `.github/` or to
  `tools/validate.py` selects every check; `--affected [REV]` prints one JSON
  line `{"checks": [...], "jobs": {...}}` and a readable summary on stderr.
- `.github/workflows/ci.yml`: a first `changes` job (`ubuntu-latest`, full
  history). For a PR whose base is `aux_controller` it runs
  `--affected <base sha>`; every other event runs `--affected` without a
  revision. Every other non-tag job gets `needs: changes` and an `if:` on its
  flag. Tag-only jobs are unchanged.
- Notes in `docs/development.md` (Checks before a PR, CI, adding a check) and
  the root `CLAUDE.md` CI rule.

**Steps:**

- [x] 1. Record this plan; status `in progress`.
- [x] 2. `CI_JOBS`, `affected()` and `--affected` in validate.py. Tests
  (`AffectedTest`, a temporary git repo): docs-only, plans-only, firmware,
  protocol, host, workflow and validate.py changes; an unknown revision
  (fail open); no revision; the needs closure (a guide-only change selects
  host-linux-tests, firmware-package, apt-repo, linux-package and ros-deb).
- [x] 3. The `changes` job and the job gates in ci.yml. Test (`CiJobsTest`):
  every non-tag job but `changes` is in `CI_JOBS` with the workflow's
  `needs` (less `changes`), its `--only` checks (matrix values included) and
  its gate expression.
- [x] 4. Notes in docs/development.md and the root `CLAUDE.md`.
- [x] 5. Gate: `python tools/validate.py full`, zero warnings; what the PC
  can't run is left to CI.
- [x] 6. Status, handoff, PR into `aux_controller`.

**Exit criteria:** the tests pass; on a PR into `aux_controller` the
`changes` job prints the selection and unselected jobs report skipped; every
other event runs every job. This PR changes `.github/` and validate.py, so
its own CI selects everything; Phase 1's PR is the first filtered run.

**Review follow-up (2026-12-03).** The PR #150 review found two gaps, fixed
in the review follow-up PR: pushes to `aux_controller` now run every job,
and `CiJob.inputs` lets a job name files its own steps run outside its
checks (`linux-install`'s installed-package smoke scripts, which the `deb`
check's inputs exclude with `host/test`). Tests: a smoke-script change
selects `linux-install` and `linux-package`; every job input is a file its
steps name. PR #152 was the first filtered run: `guide-preview` was skipped
(a `protocol/` change selects every other job).

### Phase 1 — Link protocol library

- **Scope:** the transport-agnostic aux link in `protocol/` (pure C++20, no
  allocation after construction):
  - the link frame (header, payload, CRC-16) and its codec, with lengths fixed
    per session for each exchange kind and direction;
  - the two exchange kinds, cyclic and mailbox, with the "mailbox exchange
    follows" and "mailbox pending" flags (the previous-request sequence rule
    is carried by the frame and enforced by the session code of Phases 4 and
    5);
  - the cyclic command and state images built from a channel list, for the
    raw-I/O classes (PWM/DIR motor, quadrature encoder, servo), with the
    config epoch, arm generation and force bits;
  - the mailbox message set and its fragment stream;
  - the session messages: HELLO (transport, app or bootloader, pin table),
    CONFIGURE (per-channel records and answers), START;
  - the aux link version and the mailbox frame length constant.
- **Tests:** round-trip, exact-length and malformed-input cases for every
  codec; fragmentation and reassembly with loss and reordering at the
  boundaries; epoch, sequence and node-id handling. In `protocol/test/`,
  registered in the firmware native build.
- **Out of scope:** bus wrapping (SPI padding and the like belongs to each
  transport), any transport driver, firmware or host use, the closed-loop
  class (Phase 8). The aux link is board-internal, so the host wire and core
  version are unchanged.
- **Gate:** `gen native fw fw-nolog host-win` (the `protocol/` row: the host
  library builds `protocol/` too).

Next: Phase 1 is done (in review again after the PR #152 review fixes below).
The spec added two golden empty-image frames, and the Phase 2, 4 and 5 scopes
were edited.

**Decisions (2026-12-02):**

- Layout: headers in `protocol/include/drivelink/protocol/aux_link/`, sources
  in `protocol/src/aux_link/`, namespace `drivelink::protocol::aux_link`, all
  in the existing `drivelink_protocol` library (firmware, host vdev and aux
  targets link one library).
- The byte-level spec is `docs/protocol/aux-link.md`, marked board-internal
  and versioned on its own (aux link v1), with golden frames the tests check.
- The mailbox frame is **32 bytes**, so an I2C mailbox exchange costs about
  1.5 ms and two or three servo aux share a 400 kHz bus at 100 Hz.
- The mailbox stream is **stop-and-wait** per direction: one fragment in
  flight, a u8 fragment sequence and an ack, resend until acked, duplicates
  dropped and acked again.
- Session start: until CONFIGURE the cyclic image is **empty** (zero
  channels, epoch 0). Every mailbox message is a DriveLink request with an
  aux response, HELLO included; the aux never pushes.
- At most **16 channels** per aux; force and fault bits are u16 masks in the
  cyclic headers, as the design has them.
- Messages: HELLO, CONFIGURE (per-channel answers), START, COUNTERS (eight
  aux-side u32 counters) and UNSUPPORTED for an unknown request id.

**Review decisions (2026-12-03).** An independent review of PR #152 and the
design review of PR #150 found problems in the session contract; the user
decided each in the session "I2C support for aux controller", and the item
marked (*) in this session. They supersede the stop-and-wait and "before
CONFIGURE" decisions above.

- **One-time transitions** (B1): an empty image is acted on once, not on
  every frame. The aux drops its config only on an empty command after at
  least one good command with its current epoch since START. DriveLink
  restarts only from running: on a new session id, or an empty or
  unconfigured reply after at least one good reply with the new epoch. The
  empty image lasts "until START".
- **New-session flag** (I1): command FLAGS bit 1. DriveLink sets it from boot
  and the aux resets its mailbox streams on every flagged command. (*)
  DriveLink clears it once a reply's SEQ echoes a flagged command (not at the
  first HELLO response, which would reset the HELLO exchange itself on every
  tick). `reset()` keeps the FSEQ counter on purpose.
- **Window of two** (I3): two fragments in flight, matching the one-late
  ack: one fragment per mailbox exchange, no duplicates without loss. Found
  while testing: go-backs wait one exchange longer each time (up to three)
  so a periodic loss pattern can't stall the stream, and a receiver after a
  reset starts only on a message's first fragment.
- **REJECTED** (M3): response `0xFE` (request id, reason: malformed, wrong
  state). A request fails after 16 mailbox exchanges without progress and is
  sent at most 3 times (`kRequestStallExchanges`, `kRequestAttempts`).
- **Node id** (I2): checked after the CRC, `FrameError::NodeId`.
- **One tick ahead** (design review): FLAGS bit 0 in command n announces a
  mailbox exchange right after cyclic exchange n+1.
- **Latch until a newer arm generation** (design review): STATUS bit 0 and
  every motor's force stay until a command carries a newer arm generation;
  `armGenNewer()` (wrap-aware u16).
- **sample_offset_us** is from the start of the previous cyclic exchange;
  mailbox exchanges don't count.
- Minor: HELLO must carry link version 1 (M1); a force bit on a non-motor
  channel is malformed (M2); the firmware version is 3x u16 (M4); the
  previous-request sequence rule moves to the Phase 4 and 5 scopes (M5);
  more tests (M6); the Phase 5 scope notes the stack budget (M7).

**Plan (wire format, all little-endian):**

- Frame: `version u8 | kind u8 | node_id u8 | seq u8 | payload | crc16`, the
  CRC-16/CCITT-FALSE over everything before it. Kinds: cyclic request `0x01`,
  cyclic reply `0x81`, mailbox request `0x02`, mailbox reply `0x82` (bit 7 =
  reply, which also catches a looped-back frame). A receiver decodes at the
  length its own layout gives; trailing bytes (transport padding) are ignored.
  A request carries DriveLink's sequence for that kind; a reply carries the
  sequence of the last good request of its kind.
- Cyclic command: `arm_gen u16 | flags u8 (bit0 mailbox follows) |
  force_mask u16 | epoch u16`, then per channel: motor `duty i16` (±32767 =
  ±1.0), encoder nothing, servo `output_us u16, fallback_us u16`.
- Cyclic state: `session_id u16 | epoch u16 | status u8 (watchdog tripped,
  unconfigured, mailbox pending) | fault_mask u16`, then per channel: encoder
  `count i32, sample_offset_us u32` (from the previous exchange's start),
  motor and servo nothing.
- The empty layout gives 13-byte frames each way. The node decodes a reply
  with its configured layout and, failing that, as the empty image at the
  start of the buffer, so it notices an aux that reset or lost its config.
- Mailbox frame, 32 bytes: after the frame header `fseq u8 | ack u8 | msg_id
  u8 | index u8 (bit7 last) | len u8`, up to 21 data bytes, zero padded.
  `fseq` 0 = no fragment. A fragment out of order drops the partial message.
  Messages are at most 1024 bytes. (Replaced by the window of two, above.) A mailbox exchange is wanted only while a
  side has a fragment or an ack to deliver.
- Messages (response id = request id | 0x80): HELLO (link and firmware
  version 3×u16 + u32 build id, MCU kind, unique id, transport, app or
  bootloader, maximum cyclic lengths, the pin table: code, unsafe-at-reset
  flag, and per capability function, peripheral kind, unit, channel);
  CONFIGURE (timeout, epoch, channel records: motor pins + `pwm_freq_hz`,
  encoder pins + pull-up + `glitch_ns`, servo pin + `pwm_freq_hz`; the answer
  has a reason per channel); START (epoch); COUNTERS; UNSUPPORTED.

**Steps:**

- [x] 1. Record this plan; status `in progress`.
- [x] 2. Frame codec (`frame.hpp`). Tests: round trip, exact length,
  padding, bad version, kind, CRC and short buffer.
- [x] 3. Channels and cyclic codecs (`channels.hpp`, `cyclic.hpp`). Tests:
  layout lengths, round trip per class, epoch and node id fields, the
  empty-image fallback, malformed input.
- [x] 4. Mailbox fragments and the stop-and-wait endpoint (`mailbox.hpp`).
  Tests: loss each way, duplicates, reordering and reset mid-message, the
  21-byte and 1024-byte limits, idle.
- [x] 5. Session messages (`session.hpp`). Tests: round trip of each, a
  full pin table, truncated and oversized input, unknown ids.
- [x] 6. `docs/protocol/aux-link.md` with golden frames, the README source
  map, design §5.2–5.5 and the open points.
- [x] 7. Gate: `python tools/validate.py --only gen native fw fw-nolog
  host-win`, zero warnings.
- [x] 8. Status, handoff, PR into `aux_controller`.
- [x] 9. Review fixes (above): library, tests, spec, design §5, the Phase 2,
  4 and 5 scopes, status; the gate again.

**Exit criteria:** every codec and the mailbox stream have native tests; the
gate is green; the spec's golden frames match the tests.

### Phase 2 — Transport spike (SPI and I2C)

- **Scope:** settle the open bus facts on two ESP32-S3 devkits before building
  on them. A minimal S3 slave and a DriveLink-side test app (in the manner of
  `firmware/test/uart_comm`) exchange Phase 1 frames on both buses:
  - **SPI** at 1 kHz and 2 kHz, each cyclic exchange followed by a mailbox
    exchange: the slave's re-arm time and the gap the master must leave, lost
    and bad frames, master queue and fetch cost inside a real-time task,
    jitter of the exchange start, the highest clean clock on jumper wires;
  - **I2C** at 400 kHz and 100–200 Hz: the IDF v5.5 slave driver (v2) with a
    preloaded reply and repeated start, two slave addresses on one bus (two
    firmware instances or a second address on the slave), transfer time
    against the §5.8 estimate, a forced stuck SDA/SCL and the master's
    9-pulse recovery, the slave's own SCL-low release;
  - the exchange-start event on both and its jitter: the NSS edge on SPI; on
    I2C, whether the IDF slave driver (v2) exposes an address-match event or
    only its receive and request callbacks, and what a start-condition GPIO
    interrupt sees when the master addresses another slave (design §5.6);
  - an I2C slave flushing leftover TX bytes at each new transaction, after a
    master read only part of a reply;
  - the **one-tick-ahead mailbox** (design §5.4) on both buses: a mailbox
    exchange back to back after a cyclic one, with both replies preloaded on
    the slave and the mailbox reply rebuilt after each mailbox exchange. If a
    bus can't do it, the fallback (the mailbox exchange replaces the next
    cyclic one) goes into the design and the Phase 4 and 5 scopes;
  - `sample_offset_us` against the previous cyclic exchange's start.
- **Output:** measurements and conclusions in the status notes (and the
  hardware log); design changes if a bus can't do what the design assumes.
  Whether the spike code is kept as the seed of Phases 5 and 6 or thrown away
  is decided in the phase plan.
- **Gate:** a bench phase: it merges only with its bench runs done and
  recorded in the hardware log. Zero-warning builds of the spike apps (by
  hand, or as a check if the plan keeps the code), plus `gen native` and the
  rows for anything else it touches.

Next: Phase 2 is done (in review). Bench state: the bench board (COM3) is
back on its normal firmware and layout (checked 2026-12-03, after the
review re-run too); the second devkit (COM5) stays on the spike. The raw results
are in `build/spike_results/*.jsonl` (local, not committed).

**Decisions (2026-12-03):**

- Bench: the bench board (COM3, CH343) is the DriveLink-side master, the
  second devkit (COM5, CH343) the aux-side slave. The user allowed flashing
  both and driving their bus and timing pins (no motor attached), the forced
  stuck-bus faults included; the bench board's normal firmware and saved
  layout are restored at the end. The spike uses the firmware's partition
  table, so NVS is kept.
- One IDF app, `firmware/test/aux_link_spike/`, the role and the test picked
  over a UART0 console (921600 baud, the CH343 port: one cable per board),
  results as JSON lines; a Python runner drives both boards.
- The spike code is kept as a reference, built by hand (no validate check);
  Phase 6 deletes it once the S3 target covers its drivers.
- I2C slave: measure the IDF v5.5.2 slave driver v2 first. Its source
  (`i2c_slave_v2.c`) stretches SCL on address match, runs the receive and
  request callbacks in that ISR and clears the stretch only in
  `i2c_slave_write`, which is not ISR-safe; it also resets a dirty TX FIFO
  (32 bytes). If v2 stretches or can't serve a back-to-back mailbox, a
  register-level (`i2c_ll`) slave with its own ISR is tried too, and the
  winner is Phase 6's.
- Wiring (same GPIOs on both boards): SPI on the FSPI IOMUX pins CS 10,
  MOSI 11, SCLK 12, MISO 13; I2C pairs 8/9 (slave I2C0) and 4/5 (slave
  I2C1, a second address), point to point: the master's I2C0 outputs drive
  both pairs and its input is routed to the addressed slave's pair before
  each transfer (no breadboard to join the lines). Both slaves see every
  START and address; the test can't see one slave corrupting the other's
  transfer, which Phase 9's real shared bus covers. A marker line slave
  GPIO 14 → master GPIO 14, and GND. Internal pull-ups only: I2C runs at
  100, 200 and 400 kHz and the results give the highest clean clock.
- Timing end to end: the slave pulses the marker when it samples and
  reports the offset from its exchange-start event; the master timestamps
  the marker, converts the offset with its own recorded exchange start and
  logs the error. The master also reads back its own CS edge (input on the
  CS pin) for the queue-to-edge latency.
- Results in [phase-2-results.md](phase-2-results.md); status gets a summary
  and the hardware log a row per run.
- Found while building (2026-12-03): the console runs at 115200 (921600
  needs IDF's custom-UART console option; 115200 is enough and matches the
  boot log). The runner has a `--wire-check` that drives each jumper both
  ways before a run.
- **SPI mailbox exchange (user decision, 2026-12-03): packed.** Back to back,
  the S3 slave needs 18 µs after CS rises to load its next reply and IDF's
  master leaves about 21 µs between queued transactions: 0 loss up to
  26.67 MHz, 1.6–5.4 % of mailbox exchanges failed at 40–60 MHz (cut
  short, or the previous reply again: corrected in step 6, which also
  counted the stale ones). Packing
  the announced mailbox frame into the cyclic exchange's CS frame (cyclic
  frame padded to 4, then the 32-byte mailbox frame) gave 0 errors at every
  clock up to 60 MHz with one queue/fetch per tick. Design §5.4/§5.7 and the
  later scopes change in step 6.
- **SPI measurements so far** (10 MHz unless noted, 1 and 2 kHz, 10–20 k
  exchanges each, 0 lost cyclic frames): queue 5 µs, fetch 2.5 µs (max
  20/8), queue→CS edge 26–27 µs (max 43); cyclic exchanges clean to
  60 MHz both ways, at 80 MHz the slave receives but its replies fail (S3
  slave TX limit 60 MHz); `sample_offset_us` converted from the master's
  CS-edge time is within −4…0 µs of the marker, from the queue time
  −46…−26 µs (so `bus.spi` should record the CS edge, or the queue
  time plus a measured latency).
- **I2C driver v2 measurements so far** (servo layout: 29 B down, 13 B up;
  internal pull-ups only): 100, 200 and 400 kHz at 100 and 200 Hz, both slave
  modes, every exchange clean (1–2 k each). Transfer time is the bit
  estimate plus about 100 µs (pre) or 110–130 µs (req): 4.09 ms at 100 kHz,
  2.09 ms at 200 kHz, 1.11–1.13 ms at 400 kHz. Address-match stretch: 1–2 µs in
  `pre` mode (preloaded reply, stretch cleared from on_request), 13 µs
  (max 35) in `req` mode (reply written by a task). The first SDA fall after
  ≥ 500 µs idle is a reliable START event (1 per exchange); on_receive comes
  at the repeated-start read address match, not at the exchange start.
- **Found: the I2C transfer timeout must be ≥ 2 FreeRTOS ticks.** The IDF
  master converts `xfer_timeout_ms` with `pdMS_TO_TICKS` (rounds down), so
  10 ms is one 10 ms tick and expires anywhere from 0 to 10 ms: transfers
  then failed (`ESP_ERR_INVALID_STATE`) or stalled 2–4 ms, varying by boot.
  With 30 ms, 8 runs × 1000 at 100 kHz were clean. The IMU module already
  passes `msToTicksCeil(timeout)+1` ticks; Phase 5's `bus.i2c` must too.
- **I2C driver v2, the rest of step 4** (400 kHz, 100 Hz, 1000 exchanges per
  run unless noted): back-to-back and packed mailbox exchanges clean in both
  modes (cyclic 1.12 ms + mailbox 1.65 ms back to back, 2.62 ms packed); two
  addresses (two controllers on the slave board, both pads seeing every
  START) clean, one START per tick on each, so the second address's
  START-detector event is the first address's START (its request arrived
  1.87 ms after it); `sample_offset_us` against the START edge −8…−4 µs
  (pre) and −3…−2 µs (req), against the transfer call −113…−35 µs (call →
  START 33 µs, max 109); stuck SDA or SCL held 100 ms by the slave: 3 master
  resets, back in 90–99 ms; master dying mid-read (SCL low 50 ms): 1 reset,
  back in 52–61 ms. The request-received callback lags the START by the
  request's bit time plus 21–31 µs; the real SCL period at 400 kHz with
  internal pull-ups is about 6 % longer than nominal (73 µs extra over a
  61-byte request).
- **Found: an S3 slave on driver v2 never recovers from a partial read.**
  After a master reads part of a reply (or aborts mid-read), every later
  reply arrives shifted by one byte: the slave sends its own address byte
  (0x51) and then the FIFO, for good. On the S3 `i2c_slave_write`'s
  dirty-FIFO reset isn't built (only for targets that can't read the stretch
  cause); resetting the TX FIFO or the FSM ourselves doesn't clear it either.
  Re-creating the slave device (a peripheral reset) does: re-created when
  bytes were left over, 142 of 142 partial reads recovered; re-created
  before every reply (236 µs, max 493, with allocations) too. (One stuck-bus
  run in 12 that never recovered was first counted against the slave here;
  the review below showed it was the master.)
  Design §5.7's "flush leftover TX bytes" is not enough on the S3.
- **User decisions (2026-12-03), after step 4:**
  - Build the register-level I2C slave now (step 5): its own ISR, the reply
    preloaded, and a peripheral reset and reconfigure before every reply,
    without allocation. It is Phase 6's slave if it passes.
  - I2C packs the mailbox frame into the cyclic transfer, like SPI.
  - The aux's I2C exchange-start event is the request-received moment minus
    the request's write time (only its own address counts; no wire change).
    Step 5 also measures a first-byte timestamp (an RX FIFO watermark of 1)
    minus two bytes, which is less sensitive to the real SCL period.
  - DriveLink's `bus.i2c` takes each exchange's start as the transfer call
    time plus 33 µs (no interrupt; error under 80 µs at 100–200 Hz).
- **Register-level slave (step 5, `i2c_slave drv=ll`):** its own ISR on the
  controller, the reply preloaded into the TX FIFO, and before every reply a
  peripheral reset and reconfigure (14 µs typical, max 57, reply build
  included, no allocation). Every suite clean: 100/200/400 kHz at 100 and
  200 Hz, packed mailbox, two addresses, 142 of 142 partial reads recovered
  (with only the FIFOs reset instead, the same permanent shift as v2, so it
  is the S3 controller, not the driver), 12 stuck-bus runs back in 52–98 ms
  with at most one bad reply each. Address-match stretch 5 µs. The S3 raises
  transfer-complete for every STOP on the bus, addressed or not, so with two
  addresses each slave also reloads after the other's exchange (harmless).
  Start estimates against the START edge: request-received minus the bit
  time +20…+24 µs (69 µs for a 61-byte packed request); the first request
  byte (RX watermark 1) minus two bytes −6…0 µs; end to end through the
  marker −4…+3 µs. Once per bus fault the first-byte time was stale (from
  the aborted transfer).
- **User decision (2026-12-03), after step 5:** Phase 6's I2C exchange-start
  event is the first request byte minus two bytes, with a sanity check that
  falls back to request-received minus the write time.
- **Independent review (2026-12-03, before the PR, at the user's request):**
  a fresh reviewer read the branch. Fixed: the wire doc's SPI packed layout
  now matches what was measured (both mailbox frames at one offset L, the
  longer cyclic frame rounded up to 4); the register-level slave's ISR and
  task (different cores) share state under a spinlock and the reply is
  built in a staging buffer; its teardown frees the interrupt before the
  task; figures corrected (start estimate late, not early; reset time by
  layout). Its point that resetting after every STOP on the bus can make an
  aux miss an exchange that follows another aux's STOP closely led to a
  narrower rule: reset after a STOP only if the transfer touched this slave
  (addressed, a TX byte gone, or the last reload met a busy bus). A first
  try with "addressed" alone left one stuck-SDA run in 12 bad for good,
  and its bytes showed the fault was the **master**: after the stuck-SDA
  recovery it read `19 19 …` and then only zeros while the slave got every
  request. The same signature explains every earlier "stuck-bus run shifted
  for good" (4 in about 60 stuck-SDA runs, driver v2 and register level).
  The S3 master's `i2c_master_bus_reset` resets only the FSM; re-creating
  the master bus after each reset (`reinit=1`) was tried, but the fault
  didn't recur in 24 more runs with or without it, so the cure is open
  (Phase 5 detects and re-creates, Phase 7 checks). The LL suites were
  re-run on the final code (these numbers are in the results). Recorded as
  open: a packed transfer the aux didn't expect (design §13), and the
  shortest gap between two aux's exchanges (Phase 9).

**Steps:**

- [x] 1. Record this plan; status `in progress`.
- [x] 2. App skeleton: console, role and test commands, JSON output, the
  runner `run_spike.py`, frames from the Phase 1 codecs for a raw-I/O
  layout (4 motors, 4 encoders) and the 16-channel worst case; the master
  loop on `rtos_util::TaskTimer`. Zero-warning `idf.py build`.
- [x] 3. SPI: master queue/fetch with zero timeout at 1 and 2 kHz (their
  cost, CS loopback latency, exchange-start jitter), slave re-arm time, a
  back-to-back mailbox exchange after each cyclic one, the clock sweep
  10/20/40/60 MHz, CRC and sequence loss, `sample_offset_us` end to end.
  Bench runs.
- [x] 4. I2C with driver v2 at 100/200/400 kHz and 100–200 Hz: transfer time
  against §5.8, stretch time, preload, the exchange-start event (address
  match, callbacks, a START GPIO interrupt) and a START aimed at the other
  address, TX flush after a partial read, back-to-back mailbox, forced
  stuck SDA/SCL with the master's 9-pulse recovery, the slave's SCL-low
  release, `sample_offset_us`. Bench runs.
- [x] 5. Register-level I2C slave (the user chose to build it after v2's
  partial-read finding): a peripheral reset before every reply, packed
  mailbox, the request-received and first-byte start estimates against the
  START edge; the same suites. Bench runs.
- [x] 6. Results and conclusions (back to back or the fallback per bus, decided: packed on both; the
  I2C exchange-start event, the highest clean SPI clock); design §5.4,
  5.6, 5.7, §13 and the Phase 4, 5, 6 and 9 scopes; hardware log; restore
  the bench board's normal firmware and check its saved layout.
- [x] 7. Gate: `python tools/validate.py --only gen native` plus the rows of
  anything else touched, and the spike's `idf.py build` by hand with zero
  warnings. Status, handoff, PR into `aux_controller`.

**Exit criteria:** every scope item has a measured result or a recorded
reason it couldn't be measured; each bus has a back-to-back-or-fallback
decision (met: both buses pack the mailbox, a third option the user
chose); the I2C exchange-start event and Phase 6's slave approach are
chosen; the bench board is back on normal firmware with its layout intact.
Size estimate: 2000–2800 changed lines, one PR.

### Phase 3 — Core hook and shared logic

- **Scope:** DriveLink changes with **no behaviour change** for existing
  types:
  - the core **end-of-tick hook** for instances (`Instance`, `loop.cpp`), with
    native tests and the core README;
  - the **parameterised refactor** of `actuator.pwm_dir`,
    `feedback.quadrature` and `actuator.servo_pwm` logic (item ids, diag codes,
    backend factory as traits), so a second instantiation is possible;
  - the **seam changes**: `QuadratureCounter::read` returning count, sample
    time and "new sample"; the velocity estimator skipping stale samples and
    taking dt from its caller (the local backend passes the nominal period ×
    elapsed ticks, as today, so local results don't change);
    `ServoOutput::setFallback` (no-op locally);
  - the **emergency-stop flag**: a generated per-type flag in `protocol/defs`
    (and the generator) that puts a type on the core's emergency-stop list,
    actuators implicitly, replacing the category test in `core.cpp`; native
    tests that a flagged non-actuator type gets `emergencyStop()` on the
    watchdog, stall and Shutdown paths;
  - the **cascade and estimator libraries**: the pure logic of
    `controller.cascade_pid` and the quadrature velocity estimator move into
    pure C++20 libraries beside `pid`, buildable for the aux targets;
    `controller.cascade_pid` becomes a thin wrapper of core bindings.
- **Tests:** the existing motor, servo and controller native tests pass
  unchanged against the refactored code; new tests for the hook, the
  estimator with skipped samples and a caller-given dt, the fallback calls,
  the emergency-stop flag, and the libraries on their own.
- **Gate:** `gen native fw fw-nolog host-win` (vdev builds the pure types). A
  bench regression smoke of a local motor under
  `controller.cascade_pid` and a servo if the phase plan finds device
  behaviour could change.

Next: Phase 3 is done (in review). The gate passed with zero compiler
warnings (2026-12-03). Deviations from the plan: `setFallback` is called
from the owning loop only (see the Plan); `host/test/motor_smoke.py`'s
re-arm check was steadied (step 9).

**Decisions (2026-12-03):**

- Libraries: two new components beside `pid`, `firmware/components/cascade`
  (the cascade logic of `controller.cascade_pid`) and
  `firmware/components/velocity_estimator` (moved out of `mod_motor`), each
  with its README.
- Refactor shape: a **runtime traits struct** per class (`PwmDirLogic`,
  `QuadratureLogic`, `ServoPwmLogic`, public headers): the item ids of the
  shared items, the diag codes, and an `open` function that binds the type's
  own pin params and returns the backend. One compiled copy of each class.
- Second instantiation in Phase 3: the existing motor, servo and controller
  suites pass unchanged against the refactored local types, plus one test
  per class with a test-only traits (another backend factory, other diag
  codes). Phase 5 runs the full suites on the aux types.
- No bench check: device behaviour is unchanged, which the native suites
  prove; the PR says so.
- End-of-tick hook: **opt-in**. `Instance::endTick(const TickContext&)`; an
  instance opts in at start with `ctx.wantEndTick()` and the loop keeps a
  preallocated list, called in tick order after the module ticks and before
  the groups' `endTick`, never on a paused tick.
- Emergency-stop flag: an optional `emergency_stop: true` in a type YAML (an
  error on `actuator.*` types, which have it implicitly). `TypeDesc` gains
  `bool emergency_stop`. The model stores the key only when set, so the
  descriptor hash and the wire stay unchanged. Generated type docs show it.
  A fixture type drives the core tests.
- Encoder dt: the backend says whether its timing is **nominal** or
  **measured**. Nominal (the local backend): dt is the tick's `dt_s`, as
  today; a stale sample keeps the estimate and its dt joins the next
  interval. Measured (the aux backend, Phase 5): dt is the sample time minus
  the previous sample's.

**Plan:**

- Core: `Instance::endTick`, `InstanceContext::wantEndTick()`, the loop's
  end-tick list (`loop.hpp/.cpp`), the emergency list from
  `desc->emergency_stop` (`core.cpp`, `safety.cpp`), core README.
- Generator and defs: `tools/gen/model.py`, `emit_cpp.py`, `emit_docs.py`,
  `TypeDesc::emergency_stop` in `protocol/.../defs.hpp`, `docs/protocol/definitions.md`,
  a `fixture.estop` fixture type, regenerated outputs.
- `velocity_estimator`: `update(count, dt_s, …)` as today plus `skip(dt_s)`
  for a stale sample under nominal timing (the dt joins the next interval).
- `cascade`: the mode switch with bumpless transfer, the hold until a fresh
  command, the limits and the two `pid::Kernel`s (public fields). The caller
  says per tick whether the active input has a fresh command (receipts on
  DriveLink, a command counter on the aux later).
- `mod_motor`: `PwmDirLogic` and `QuadratureLogic` with traits;
  `QuadratureCounter::read(QuadratureSample &)` (`count`, `time_us`,
  `fresh`) and its timing kind; `controller.cascade_pid` a thin wrapper of
  core bindings around `cascade`.
- `mod_servo`: `ServoPwmLogic` with traits; `ServoOutput::setFallback(ticks)`,
  called whenever the park snapshot changes (`hold_park`, park ticks, config
  valid, fault); a no-op in the IDF and vdev backends, recorded by the fake.
  (Changed while building: called from the owning loop only, at the end of
  each tick, arm transition and action when the value changed, not from the
  monitor: a monitor call could race a loop call and leave a stale park
  pulse after a fault. The frame is built on that loop, so the next tick
  carries the change.)
- The fakes, the vdev servo simulator, the host and native CMake lists, the
  `mod_motor`, `mod_servo` and `pid` READMEs.

**Steps:**

- [x] 1. Record this plan; status `in progress`.
- [x] 2. End-of-tick hook. Tests: called after every module tick of the loop
  and before the groups' end of tick, only on opted-in instances, in tick
  order, not on a paused tick, `dt_s` and `now_us` as the tick's.
- [x] 3. Emergency-stop flag (generator, defs, core). Tests: gen (the key,
  the actuator error, the descriptor hash unchanged for today's defs); core
  (a flagged non-actuator fixture gets `emergencyStop()` on the watchdog,
  loop-stall and Shutdown paths; an unflagged one doesn't).
- [x] 4. `velocity_estimator` component and the encoder seam. Tests: the
  existing estimator tests, a stale sample skipped, nominal dt accumulated,
  measured dt.
- [x] 5. `cascade` component; `controller.cascade_pid` as a wrapper. Tests:
  `test_motor_modules` unchanged, plus library tests (mode switch, hold,
  fresh command, limits, reset).
- [x] 6. `PwmDirLogic` and `QuadratureLogic` with traits. Tests:
  `test_motor_hardware` unchanged, plus a test-traits instantiation of each.
- [x] 7. `ServoPwmLogic` with traits and `setFallback`. Tests:
  `test_servo_module` unchanged, the fallback calls (park and trim changes,
  config invalid, fault, `stop_pwm` gives 0), a test-traits instantiation.
- [x] 8. Docs and READMEs; later scopes if anything moved.
- [x] 9. Gate: `python tools/validate.py --only gen native fw fw-nolog
  host-win`, zero warnings. The first run failed `host-integration` in 2 of
  5 runs at `motor_smoke.py`'s re-arm check, which asked for an exact 0.0
  duty after re-arm in position mode: the 50 Hz mock plant can still cross
  an encoder count after the watchdog stop, so the hold drives a tiny duty.
  The cascade code path is unchanged (moved line for line); the base
  branch's vdev passed 5 of 5, so how often it shows is not settled. Fixed
  at the user's request: the check now asks for `waiting_for_command`,
  |duty| below the mock's 0.02 deadband and no applied duty; then 6 of 6
  runs and the whole gate passed.
- [x] 10. Status, handoff, PR into `aux_controller`.

**Exit criteria:** every existing motor, servo, controller and core test
passes unchanged; the new tests pass; the gate is green with zero warnings;
the descriptor hash is unchanged. Size estimate: 2500–3500 changed lines,
mostly moved code; one PR.

**Independent review (after the merge, 2026-12-03):** a fresh reviewer
found no behaviour change for existing types. Fixed in a follow-up PR:
- A measured encoder sample whose time is not after the previous one (an
  aux time-base reset, a reordered reply) now becomes the new base
  (`VelocityEstimator::rebase`), keeping the velocity. Before, the time base
  moved while the estimator kept the old count, so the next interval paired
  one sample's time with another's count. `update()` checks the caller's dt
  before adding skipped time.
- Tests the plan promised and missed: a nominal counter's stale ticks
  through the module, subscriptions latching after the end-of-tick hooks,
  the servo fallback following `park_position` and a monitor-raised fault,
  the generator's loop-type error, and an exact cascade re-arm test
  (integrators cleared, zero duty at rest), which the host smoke's relaxed
  check points to.
- `ServoOutput::setFallback`: a backend starts at 0 and keeps the value in
  an atomic (the servo's loop need not send its frames). README fixes.
- Found while testing: while a disarmed `hold_park` servo's park write kept
  failing, `DriverFault` cleared on each tick whose stop succeeded and was
  raised again by the next write, so it toggled every tick (as before
  Phase 3), and the fallback alternated park and 0. Safety rule changed
  (user decision, 2026-12-03): disarmed in `hold_park` with a valid config,
  `DriverFault` clears only when a park write succeeds; it stays raised,
  the output stopped and the fallback 0, while the write keeps failing.
  `stop_pwm` and an invalid config clear as before.

### Phase 4 — Aux firmware common

- **Scope:** `aux_controller/common/`, pure C++20 and target-independent:
  - the **transport interface** ("a request arrived, here is the prepared
    reply, an exchange started at t") and the slave side of both exchange
    kinds: the next cyclic reply rebuilt after each cyclic request, the next
    mailbox reply after each mailbox exchange (one tick ahead), the two
    packed into one reply for a tick that carries a mailbox exchange (SPI
    and I2C, Phase 2; the SPI padding to 4 bytes between them), and the
    previous-request sequence rule in every reply;
  - the session (HELLO, CONFIGURE validation of every record before any
    change, START, COUNTERS, REJECTED for a refused body, UNSUPPORTED for
    unknown ids), the cyclic image handling and the config epoch, the
    empty-image rule as a one-time transition (drop the config, outputs off,
    empty replies only on an empty command after at least one good command
    with the current epoch since START), the mailbox stream reset on
    every command with the new-session flag, and a new CONFIGURE after START
    (a new epoch, sent while DriveLink is disarmed, to carry a recomputed
    timeout);
  - the watchdog with safe states (motors PWM low and driver enable off,
    servos their fallback pulse), latched: every motor channel stays forced
    and STATUS bit 0 set until a command carries a strictly newer arm
    generation, while servos return to their output as soon as frames
    return (conformance case: frames resume with the same generation and
    release no motor); the
    **reversal rule**; sample timing from the exchange-start event, against
    the previous cyclic exchange;
  - pin-table checks (conflicts, peripheral capability, shared timer
    frequency, unsafe reset pins, transport pins never offered), board-file
    and address-strap handling;
  - a target HAL interface for PWM/DIR, encoder counters, servo pulses,
    driver enable and straps;
  - a **fake bus** and the **aux half of the transport conformance suite**.
- **Tests:** `aux_controller/test/native/` against a fake HAL and the fake
  bus. The phase adds the `aux-native` check (with its scoped inputs, in
  `quick`) and its CI step, and the aux rows of the checks-before-a-PR table
  in docs/development.md.
- **Gate:** `python tools/validate.py full` (a new check), which includes
  `aux-native`.

Split (user decision, 2026-12-03): the phase was estimated at 4000–5000
changed lines, so it ships as **4a** (config and channels) and **4b** (link
slave), each its own branch, PR and status row. 4b starts after 4a is merged;
Phase 5 after 4b.

**Decisions (2026-12-03):**

- Paths and names: `aux_controller/common/include/drivelink/aux_common/`,
  `src/`, namespace `drivelink::aux_common`, CMake target
  `drivelink_aux_common` (nothing named `aux`).
- CONFIGURE peripheral checks are **data-driven**: the board describes each
  peripheral kind once (how many "any" units, how many distinct frequencies
  the kind allows; LEDC 4 timers, MCPWM and PCNT one per unit). A dry run
  resolves units: fixed units (STM32 timers) share one frequency per unit,
  "any" units come from the pool, encoder A and B sit on one unit, an
  encoder on a fixed timer takes the whole timer. Greedy in record order; a
  refused record takes no resources.
- The target HAL is a **virtual interface**; the fake HAL records every call.
- The motor **driver enable** is on only while configured, the watchdog not
  tripped and at least one motor channel released; off at boot, before
  START, when every motor is forced, on a trip and on START or unconfigure.
- `aux-native`: its own CMake project, **C++20 without extensions**,
  `-Wall -Wextra -Werror`, doctest from `firmware/test/native/third_party`,
  UCRT64 GCC on Windows; in `quick`; CI runs it in the `native-tests` job.
- **Unexpected packed transfer** (design §13, for 4b): the aux decodes only
  the cyclic command, ignores the bytes after it, counts it, and keeps its
  prepared mailbox reply for the next announced exchange; DriveLink's
  mailbox reply fails its CRC and the window resends.
- Safety rule (asked first): the aux **refuses CONFIGURE and START**
  (REJECTED, WrongState) while any motor channel is released (4b; 4a gives
  `anyMotorReleased()`). START closes the old channels and opens the new.
- Safety rule (asked first): the watchdog latch and STATUS bit 0 also
  **clear when the aux drops its configuration** (the empty-image transition,
  that is DriveLink rebooted, whose arm generation restarts in RAM; or an aux
  reboot). Every output is off then and nothing runs before a new CONFIGURE,
  START and a clear force bit. A new START alone does not clear it.
- After the Phase 3 follow-up (PR #157): a channel whose hardware fails to
  open keeps its fault bit and its output off until the next START (no
  toggling), as `DriverFault` now holds while a park write fails; servo
  fallbacks start at 0 after START.

#### Phase 4a — Config and channels

Next: Phase 4a is done (in review). Phase 4b starts after its merge.

- **Scope:** board description and checks, CONFIGURE dry run, target HAL
  interface and fake HAL, latched watchdog, channel bank (motors with the
  reversal rule, servos, encoders, force bits and arm generation, driver
  enable, safe states, fault bits), the `aux-native` check and its CI step.
- **Files:** `aux_controller/CLAUDE.md`; `aux_controller/common/`
  (`CMakeLists.txt`, `README.md`, headers `time.hpp`, `board.hpp`,
  `configure_check.hpp`, `hal.hpp`, `watchdog.hpp`, `channel_bank.hpp` and
  their sources); `aux_controller/test/native/` (CMake project, fake HAL,
  tests); `tools/validate.py`, `.github/workflows/ci.yml`,
  `docs/development.md`, root `CLAUDE.md`; design §6.1, §7 and §13 and
  `docs/protocol/aux-link.md` for the latch rule.

**Steps:**

- [x] 1. Record this plan; status rows 4a `in progress`, 4b `planned`;
  Phase 3 `merged`.
- [x] 2. Skeleton and the `aux-native` check (validate.py `Check`, `quick`,
  `CI_JOBS`, ci.yml, docs/development.md). Tests: one smoke case;
  `tools/tests` still agree with `ci.yml`.
- [x] 3. Board (`board.hpp`): reserved pins (transport, straps, enable),
  pin table and pool consistency, limits, node id plus straps (I2C
  0x08–0x77). Tests: each board error, strap sums, address range.
- [x] 4. CONFIGURE dry run (`configure_check.hpp`). Tests: every
  `ConfigResult`, check order, a refused record taking nothing, pools and
  frequency domains, fixed-unit frequency sharing, encoder A/B on one unit,
  an encoder taking a whole timer, the resolved plan.
- [x] 5. HAL interface, fake HAL, watchdog. Tests: trip after the timeout
  (u32 wrap), latch held on the same generation, released on a strictly
  newer one (wrap-around), cleared on dropping the config.
- [x] 6. Channel bank. Tests: everything off after START until commanded;
  force bits; a trip forces motors, drops the enable and puts servos on
  their fallback; servos return with frames, motors only on a newer
  generation; the reversal rule (zero, a PWM period, then DIR, whatever
  commands arrive in between; DIR only with a nonzero compare); the enable
  rule; encoder reads; a failed open gives a held fault bit and no output;
  `anyMotorReleased()`; stop closes everything.
- [x] 7. Docs: READMEs, design and `aux-link.md` (latch clearing), later
  scopes.
- [x] 8. Gate: `python tools/validate.py full`, zero warnings; checks the PC
  can't run are named in the PR and left to CI. 2026-12-03 at 013fd3a: 15
  checks passed; `ros-jazzy`, `ros-deb` and `ros-deb-install` unavailable
  (Docker not running), left to CI. The first run failed `gen` (the VS Code
  check picker lacked `aux-native`) and `guide` (no `build/guide-venv` in
  the worktree); both fixed.
- [x] 9. Status, handoff, PR into `aux_controller`.

**Independent review (2026-12-03, before the PR, at the user's request):**
a fresh reviewer found no safety hole in the channel paths (force bits,
latch, enable order, DIR only with a nonzero output, servo fallback, time and
generation wrap). Fixed:
- `checkBoard` didn't bound or check pools, so a board with six pools could
  write past the dry run's pool array: it now refuses more than five pools,
  a GPIO or unknown kind and duplicates (`Pools`), a kind both pooled and
  fixed (`MixedUnits`), a function its kind can't serve and a fixed unit
  with "any" channel (`Capability`).
- An encoder whose A and B can never share a unit now gets `PinFunction`
  (a board property), not `PeripheralBusy`.
- `Watchdog::disable()` also forgets the last arm generation, so a trip
  before a rebooted DriveLink's first command takes the new generation.
- After `start()` DIR counts as unknown: the first nonzero output waits one
  PWM period, as after a reversal.
- `aux-link.md` states the CONFIGURE timeout rule (1..1000, else REJECTED
  malformed); `aux-native` no longer passes an unused CMake variable.
- Tests: the fixed-channel case now exercises the same-channel rule; new
  cases for the board rules, the forgotten generation, the first output
  after START, a trip during a reversal and a reversal across the u32 wrap.

**Exit criteria:** the new tests pass; the gate is green with zero warnings;
CI runs `aux-native`. Size estimate: 2000–2500 changed lines.

#### Phase 4b — Link slave

Next: Phase 4b is done (in review). Phase 5 starts after its merge.

- **Scope:** the transport interface and the transfer framing (SPI padding
  to L, I2C concatenation, the packed mailbox frames); the slave engine (the
  next cyclic reply after each cyclic request, the next mailbox reply after
  each mailbox exchange, one tick ahead, the sequence rule, the unexpected
  packed transfer as decided above); the session (HELLO, CONFIGURE through
  the 4a dry run, START, COUNTERS, REJECTED, UNSUPPORTED, WrongState while a
  motor runs), the epoch, the empty-image one-time transition (dropping the
  config also clears the latch), the new-session stream reset; sample
  offsets against the previous cyclic exchange; the fake bus (usable by
  Phase 5's DriveLink half) and the aux half of the conformance suite.
- **Files:** `aux_controller/common/` (`transfer.hpp/.cpp`,
  `link_slave.hpp/.cpp`, `CMakeLists.txt`, `README.md`);
  `aux_controller/test/support/` (`CMakeLists.txt`, `fake_bus.hpp/.cpp`,
  moved `fake_hal.hpp/.cpp` and `test_boards.hpp`);
  `aux_controller/test/native/` (`CMakeLists.txt`, `test_transfer.cpp`,
  `test_link_slave.cpp`, `test_conformance.cpp`);
  `docs/protocol/aux-link.md`, `plans/aux_controller/design.md` (§5.5).

**Decisions (2026-12-03):**

- **START wire-layout switch:** on `START` (`Ok`), the aux opens the new
  channels (outputs off, watchdog started) and keeps replying with the
  previous wire layout (`L_old`) so `StartResponse` rides at `L_old` in the
  next packed transfer while DriveLink still clocks `L_old + 32`. It requests
  RX capacity up to `max(L_old, L_new) + 32` so SPI DMA never truncates
  `cmd(L_new)`. On RX it accepts `L_new` (at `new_epoch`) or `L_old` (and
  empty); as soon as the first valid `cmd(L_new, new_epoch)` arrives it
  switches its reply layout to `L_new` (and decodes any packed mailbox
  request at `L_new`'s offset). A retried `START` with the same pending epoch
  while waiting is idempotent (`Ok`). Documented in `docs/protocol/aux-link.md`
  and `design.md` §5.5 (no wire format change).
- **Transport interface:** passive `LinkSlave` + common `transfer.hpp`
  framing helper (pull model). `LinkSlave` provides `init()`, `onTransfer(...)`
  (SPI/I2C packed framing), separate `onCyclic(...)` / `onMailbox(...)` (for
  future UART/CAN), `poll(now)` returning whether the prepared reply changed,
  and `preparedReply()` returning the framed TX bytes plus needed RX capacity.
  Target drivers own their DMA/ISR buffers and copy out on reload with no
  re-entrant callback.
- **Fake bus location:** test-only CMake library
  `aux_controller/test/support/` (`drivelink_aux_test_support`) holding
  `FakeBus`, `FakeHal` and `test_boards`, linked by `aux_controller/test/native`
  now and by `firmware/test/native` in Phase 5; `aux_controller/common/` stays
  strictly embedded-only.
- **Counters:** keep `link::Counters` (8 wire `u32`s) unchanged; count
  unexpected packed transfers (alongside mailbox `out_of_order` and `dropped`)
  in `SlaveStats`. On a cyclic epoch mismatch, increment only
  `cyclic_epoch_mismatches` (not `cyclic_good`) and echo `SEQ`; it does
  not feed the watchdog (changed by the review below).
- **Independent review (PR #159, user decisions 2026-12-03):** START applies
  a newly accepted CONFIGURE before answering a retry idempotently, and a
  retry for the started or running epoch answers Ok; any `kNewSession`
  command drops a started configuration; CONFIGURE refuses a running or
  started epoch (REJECTED, wrong state) and any non-accepted CONFIGURE drops
  a held plan; a wrong-epoch command doesn't feed the watchdog; `hasElapsed`
  reads a negative span as "not yet"; DriveLink switches after START Ok with
  one old-layout command without "mailbox follows" and a cyclic-only switch
  transfer whose reply it ignores (spec); HELLO's frame limits are checked
  at `init()` and enforced at CONFIGURE; `init()` restarts every counter;
  the reply storage is zero up to `rx_capacity`; channel-opening calls run
  in task context. Tests: `test_link_slave.cpp` (review cases),
  `test_conformance.cpp` (eager switch growing past the empty packed
  transfer and shrinking, stale reply tail), `test_watchdog.cpp`,
  `test_configure_check.cpp`.

**Steps:**

- [x] 1. Record this plan; update `status.md` (4a `merged`, 4b `in progress`).
- [x] 2. Transfer framing (`transfer.hpp/.cpp`). Tests (`test_transfer.cpp`):
  SPI padding to `L`, I2C concatenation, packed vs unpacked offsets, TX/RX
  lengths, RX capacity across layout transitions.
- [x] 3. Link slave engine & session (`link_slave.hpp/.cpp`). Tests
  (`test_link_slave.cpp`): boot/init and `checkBoard` guard, straps to
  `node_id`, `SEQ` echoing on good/bad frames, `kNewSession` reset, `HELLO`,
  `CONFIGURE` (valid, channel reject, `timeout_ms` malformed, `WrongState`
  while motor released), `START` (`NotConfigured`, `EpochMismatch`, `Ok`,
  deferred layout switch, idempotent retry, `WrongState` while motor released),
  `COUNTERS`, `UNSUPPORTED`, empty-image one-time transition (before vs after
  first active-epoch command, latch cleared), `sample_offset_us` (u32 wrap,
  across mailbox ticks), `poll()` watchdog trip updating prepared reply,
  unexpected packed transfer, separate `onCyclic`/`onMailbox` entry points.
- [x] 4. Test-support library & `FakeBus` (`aux_controller/test/support/`):
  move `FakeHal` and `test_boards`, implement `FakeBus` (SPI full-duplex with
  RX length limit & zero-fill, I2C write-then-read with NACK, partial read,
  multi-slave isolation, simulated clock and fault injection).
- [x] 5. Aux half of the transport conformance suite (`test_conformance.cpp`),
  parameterized over SPI and I2C (plus separate-frame checks): bring-up with
  multi-fragment `HELLO` (zero duplicates without loss), reconfiguration with
  growing and shrinking layouts, watchdog trip on dropped frames and
  request-direction corruption (MOSI/SDA cut) with latch hold/release across
  `arm_gen` wrap, mailbox recovery under request/reply loss, unexpected packed
  transfer recovery, I2C partial-read byte-0 reset, I2C two-slave isolation,
  and `COUNTERS` / `Stats` accuracy.
- [x] 6. Docs: update `aux_controller/common/README.md`,
  `docs/protocol/aux-link.md`, `plans/aux_controller/design.md` (§5.5), and
  Phase 5/6 scope notes if anything refined.
- [x] 7. Gate: `python tools/validate.py --only gen native aux-native`, zero
  warnings. 2026-12-03 at 2d17c7b: `gen` (89 s), `native` (41 s) and
  `aux-native` (1 s, 73 test cases / 3,179 assertions) all passed with zero
  warnings.
- [x] 8. Status, handoff, PR into `aux_controller`.

**Exit criteria:** all existing 4a tests and new transfer, slave and SPI+I2C
conformance tests pass; the gate is green with zero warnings; docs updated.
Size estimate: 2500–3000 changed lines (one PR).

### Phase 5 — DriveLink buses, node and aux raw-I/O types

- **Scope:**
  - definitions: `bus.spi`, `bus.i2c`, `link.aux`, `actuator.aux_pwm_dir`,
    `feedback.aux_quadrature`, `actuator.aux_servo_pwm`, their diag codes;
    regenerated headers and docs;
  - the **bus API** (`start` / `poll`, exchange start times, exchange-time
    estimate) and both bus types: `bus.spi` with zero-timeout queue/fetch in
    the real-time loop, CS slots, the exchange start from its own CS falling
    edge (a GPIO interrupt) and the mailbox frames packed into the cyclic
    transaction (Phase 2); `bus.i2c` with bounded blocking transfers in a
    non-real-time loop, a transfer timeout of at least two ticks
    (`msToTicksCeil(timeout) + 1`: Phase 2 found shorter ones expire early),
    the exchange start as the call time plus 33 µs, the mailbox frames packed
    into the cyclic transfer, stuck-bus recovery (and, when every node on
    the bus replies badly after a recovery, deleting and re-creating the
    bus: Phase 2 saw the S3 master read only zeros after an FSM-only reset),
    `BusFault` and `BusRecovered`; the **bus budget** check and
    `BusOverloaded` against what the loop period leaves after the loop's
    measured run time, with I2C exchange time counted as loop run time
    (design §4.8); the optional BOOT0 pin (held low; used in Phase 11);
  - the **shared I2C port pool**: `imu.bno055` and `bus.i2c` claim ports from
    one pool, and a port claimed twice fails `start()` with `InitFailed`
    naming the owner ([#153](https://github.com/taruntom1/drivelink_v2/issues/153)
    later moves the IMU onto `bus.i2c`);
  - the **paused-action rule** (a core change): while armed, refuse a paused
    action on any loop that hosts a `link.aux` node, with native tests;
  - the **node**: the tick pattern with the end-of-tick hook, the session
    (the new-session flag until a reply's SEQ echoes it; restarted only from
    running, on a new session id or an empty or unconfigured reply after a
    good reply with the new epoch; one request at a time, retried after
    `kRequestStallExchanges` without progress, `kRequestAttempts` sends;
    REJECTED raises `LinkDown` with the reason in a record), the
    previous-request sequence rule on replies, mailbox exchanges announced
    one tick ahead and packed into that tick's cyclic transfer,
    `LinkDown` / `LinkLost` (cleared once DriveLink has disarmed) /
    `VersionMismatch` / `TimeoutTooShort`, the **automatic timeout** (max
    1000 ms; a floor above the cap raises `TimeoutTooShort`; a recomputed
    value reaches the aux by a new CONFIGURE while disarmed), node-id checks,
    NRST (held released; used for recovery later), encoder count continuity
    across aux resets;
  - the **stack budget** of the node on DriveLink's loop task: a decoded
    `Hello` is 952 bytes, a `ConfigureRequest` 392 and a `MailboxEndpoint`
    about 2.1 KiB, so these live in the node instance, not on the stack;
  - the aux raw-I/O types as second instantiations of the Phase 3 logic with
    the aux backend (atomic slots, force bits, output and fallback pulses):
    `createPwmDir`, `createQuadrature` and `createServoPwm` with their own
    traits (`mod_motor/shared_logic.hpp`, `mod_servo/shared_logic.hpp`),
    whose `open` binds the aux pin params and the `node` ref (the
    `PwmDirHw`, `QuadratureHw` and `ServoHw` structs gain the fields they
    need); the aux encoder backend reports `SampleTiming::Measured` with its
    sample times and `fresh` false on a lost cycle; the node opts in to the
    end-of-tick hook with `InstanceContext::wantEndTick()`;
  - the **DriveLink half of the conformance suite**: node against the Phase 4
    aux common (`drivelink::aux_common`) end to end over `FakeBus` from
    `aux_controller/test/support/` (`drivelink::aux_test_support`, adding
    `aux_controller` to `native`'s inputs in `tools/validate.py`), with fake
    SPI and I2C drivers for bus-specific cases (a partial I2C read, SPI
    padding, the packed mailbox frames, a packed transfer the aux didn't
    expect: design §13);
  - a **simulated aux in vdev** running the Phase 4 common code behind an
    in-process bus (a bus type only vdev registers, with no pin params; the
    phase names it), with **CTest cases** in the host suite (add, configure and
    arm aux instances; `LinkDown` without an aux; aux types by name in the CLI
    and the Tune page), and an aux case in the agent integration tests and the
    `ros` check where they already use vdev;
  - host code that picks instances by type checked against the new types
    (the Tune page and ROS joints work by item name today) and extended only
    where something filters by type name; the CLI motor smoke's
    `--modules real` names `actuator.pwm_dir` and `feedback.quadrature`
    (host/README.md) and gains the aux types only if the phase plan wants
    an aux case there.
- **Out of scope:** the S3 aux target (Phase 6), the closed-loop type
  (Phase 8), moving `imu.bno055` onto `bus.i2c` (later).
- **Gate:** `gen native fw fw-nolog host-win aux-native`, plus `agent` and
  `ros` for their aux cases (left to CI if the PC can't run `ros`);
  bare-board checks with no aux attached (instances run, `LinkDown` blocks
  ARM, the bus budget check, add/save/reload).

Split (user decision, 2026-12-03): the phase was estimated at 8000–9500
changed lines, so it ships as **5a** (bus API, node, `bus.sim`), **5b** (aux
raw-I/O types and vdev) and **5c** (SPI and I2C buses on the device), each
its own branch, PR and status row. 5b and 5c each start after 5a is merged
and need nothing from each other.

**Decisions (2026-12-03):**

- Type ids: `actuator.aux_pwm_dir` 0x24, `feedback.aux_quadrature` 0x25,
  `actuator.aux_servo_pwm` 0x26 (0x27 kept for Phase 8's
  `controller.aux_cascade_pid`); `bus.spi` 0x40, `bus.i2c` 0x41, `bus.sim`
  0x42; `link.aux` 0x48. Each sub-phase adds the definitions of the types it
  implements.
- The vdev-only bus is **`bus.sim`**: no pin params; it hosts a simulated
  aux (aux_common's `LinkSlave` on a built-in S3-like sim board and a sim
  HAL) for each node that attaches. Params: `transport` (spi or i2c
  framing, `reboot_required`), a live `present_mask` (u16, a bit per node id
  0–15, default all: clearing a bit makes that aux vanish, setting it brings
  a freshly booted one back) and a live `loss_permille` (drops that share of
  exchanges, deterministic). Its definition is in `protocol/defs`, so a
  device lists it in GetTypes, but only native builds register it (adding
  one on a device fails with `NoFactory`).
- Components: **`mod_bus`** (the bus API, `bus.sim` under `src/sim/` built
  only natively, later `bus.spi`/`bus.i2c` under `src/idf/` and the shared
  I2C port pool that `mod_imu_bno055` uses) and **`mod_aux_link`** (the
  `link.aux` node, later the aux types on `mod_motor`, `mod_servo` and
  `mod_bus`). Each with a README.
- The node is a pure **`AuxLinkEngine`** (session, cyclic and mailbox
  exchanges, retries, timeouts, counters, link state; it takes a bus
  interface and times, no core types) and a thin **`link.aux` Instance**
  (binds, diag raise/clear, arm transitions, end-of-tick, channel attach).
  The conformance suite drives the engine; core tests drive the instance.
- **Lost cycles:** a link that was cyclic drops to `LinkDown` and restarts
  its session when no good cyclic reply came for the effective timeout (the
  same clock as `LinkLost` and the aux watchdog); until then lost cycles
  only count.
- **Pause rule:** opt-in at start, `InstanceContext::refusePauseWhileArmed()`
  (like `wantEndTick()`); the core marks the loop and refuses a paused action
  there while armed. No generator change, nothing aux-specific in the core.
- **Records from the loop** (`AuxReset`, `ConfigRejectReason`): reported
  from the node's loop, which may be real-time. They come only on session
  transitions; the node also caps each code at one per second and counts
  what it drops (the console line is the only cost; fw-nolog has none).
- The aux link's **transfer geometry** (SPI padding to `L`, I2C
  concatenation, packed offsets) moves from `aux_common/transfer.hpp` into
  `protocol/` (`aux_link/transfer.hpp`) so both ends share one copy;
  `aux_common` keeps its `PreparedReply` on top of it. No wire change.

#### Phase 5a — Bus API, node and `bus.sim`

Next: Phase 5a is done and merged (PR #160).

- **Scope:** the `link.aux` and `bus.sim` definitions and diag codes; the
  transfer geometry in `protocol/`; the bus API; the `AuxLinkEngine` and the
  `link.aux` Instance (session, the new-session flag, HELLO/CONFIGURE/START
  with stall and attempt retries, a new epoch per CONFIGURE, the START
  layout switch of aux-link.md, the mailbox one tick ahead packed into the
  cyclic transfer, the previous-request sequence rule, link version and
  firmware `VERSION` checks, node-id checks, lost cycles and `LinkDown`,
  `LinkLost` only while armed and cleared once disarmed, `VersionMismatch`,
  the automatic timeout and `TimeoutTooShort`, force bits and the arm
  generation, sample times converted to DriveLink's clock, NRST held
  released through a seam, the channel attach API 5b's types use, the stack
  budget: decoded HELLO, CONFIGURE and the `MailboxEndpoint` in the
  instance); the pause rule (core); `bus.sim`; the DriveLink half of the
  conformance suite.
- **Files:** `protocol/defs/link.aux.yaml`, `protocol/defs/bus.sim.yaml`,
  `protocol/defs/diag_codes.yaml` and the generated outputs;
  `protocol/include/drivelink/protocol/aux_link/transfer.hpp` (+ source and
  `protocol/test/` cases), `aux_controller/common/` using it;
  `firmware/components/mod_bus/` (`CMakeLists.txt`, `README.md`,
  `include/mod_bus/bus.hpp`, `src/sim/` for `bus.sim`);
  `firmware/components/mod_aux_link/` (`CMakeLists.txt`, `README.md`, the
  engine, the instance, the NRST seam with a native fake);
  `firmware/components/core/` (`refusePauseWhileArmed`, the loop flag, the
  refusal, README); `firmware/main/` (REQUIRES the two components, no new
  type in `kModuleTypes`); `firmware/test/native/` (CMake links
  `drivelink::aux_common` and `drivelink::aux_test_support`; engine,
  instance and conformance tests); `tools/validate.py` (`aux_controller` in
  `native`'s inputs); docs (`aux-link.md`, design §4.1/§4.3, the core
  README, later scopes).

**Steps:**

- [x] 1. Record this plan; status rows 4b `merged`, 5a `in progress`, 5b
  and 5c `planned`.
- [x] 2. Definitions: `link.aux` (0x48: `bus` ref, `node_id`, `nrst`,
  `timeout_ms`; the signals of design §4.1; its diag codes) and `bus.sim`
  (0x42: `transport`, `present_mask`, `loss_permille`; `InitFailed`); run
  `python tools/gen/gen.py`. Tests: `gen` stays clean.
- [x] 3. Transfer geometry into `protocol/aux_link/transfer.hpp`;
  `aux_common` uses it. Tests: the geometry cases move to `protocol/test/`;
  `aux-native` unchanged and green.
- [x] 4. Bus API (`mod_bus/bus.hpp`): attach, `start(node, tx, rx_len)`,
  `poll(node)` (pending, done, failed; rx bytes; exchange start time), the
  exchange-time estimate, the framing kind; reached by `queryInterface`.
- [x] 5. `AuxLinkEngine`. Tests (`test_aux_link_engine.cpp`, scripted bus
  and aux_common's `LinkSlave` over `FakeBus`): bring-up to cyclic, the
  new-session flag, request stall and attempt retries, REJECTED and
  UNSUPPORTED to `LinkDown`, versions, node id, a new epoch per CONFIGURE,
  the START switch (one old-layout command without "mailbox follows", the
  ignored switch reply), the sequence rule, lost cycles and the timeout
  rule, the empty and unconfigured restart, aux reset, force bits and arm
  generation, sample-time conversion, the timeout floor and
  `TimeoutTooShort`.
- [x] 6. `link.aux` Instance and the pause rule. Tests: binds and signals,
  diag raise and clear (LinkLost only while armed, cleared on disarm), the
  rate-limited records, NRST held released, a paused action refused while
  armed on a loop with a node and allowed disarmed.
- [x] 7. `bus.sim`. Tests (a Core with `bus.sim` and `link.aux`): reaches
  cyclic and arms; an absent aux gives `LinkDown` and blocks ARM; an aux
  vanishing while armed raises `LinkLost` and disarms, which clears after
  the disarm; the aux coming back restarts the session; `loss_permille`
  counts lost cycles; I2C and SPI framing.
- [x] 8. DriveLink half of the conformance suite
  (`test_aux_conformance.cpp`, SPI and I2C over `FakeBus` through an async
  adapter): HELLO in fragments, reconfiguration, the START switch, lost and
  corrupt exchanges, node-id mismatch, an I2C partial read, SPI padding, the
  packed mailbox frames, a packed transfer the aux didn't expect, an aux
  reset disarmed and armed, a request-direction cut (the aux's watchdog
  flag raising `LinkLost`), mailbox retries under loss.
- [x] 9. Docs: the `mod_bus` and `mod_aux_link` READMEs, the core README
  (pause rule), `aux-link.md` (DriveLink's side), design §4.1/§4.3, the 5b
  and 5c scopes.
- [x] 10. Gate: `python tools/validate.py --only gen native aux-native fw
  fw-nolog host-win`, zero warnings.
- [x] 11. Status, handoff, PR into `aux_controller`.

**Exit criteria:** a Core with `bus.sim` and `link.aux` reaches cyclic and
arms; with the aux gone, `LinkDown` blocks ARM, and while armed `LinkLost`
disarms and clears after the disarm; the conformance suite passes on SPI and
I2C framing; the gate is green with zero warnings. No bare-board check: no
type is registered on the device and only the descriptor hash changes. Size
estimate: 4300–4600 changed lines.

**Deviations and additions while building (2026-12-04):**

- A node without channels skips CONFIGURE and START and runs cyclic on the
  empty image after HELLO (CONFIGURE needs 1..16 channels), so the exit
  criterion "bus.sim and link.aux reach cyclic and arm" holds before 5b.
- The session also restarts on a new aux session id in any phase after the
  new-session handshake, and a refusal or a bad HELLO holds the link down
  for 1 s on the empty image first; the aux-reset and dropped-configuration
  checks run before the SEQ rule, since a rebooted aux echoes none of our
  requests. In `docs/protocol/aux-link.md` ("DriveLink's side").
- `core_os::firmwareVersion()` was added for the HELLO VERSION check (not in
  the file list).
- `bus.sim`'s I2C node ids are 0x08..0x17: aux_common refuses an I2C board
  whose address is not a valid one.
- The bus's `detach` runs only when a node's own start fails: the core
  destroys instances in layout order, so no destructor calls a bus or node.
- The NRST native fake is in `mod_aux_link/src/native/`; the engine tests'
  rig is shared with the conformance suite (`aux_link_rig.hpp`).
- Core-level tests that expect records run the node on a non-real-time
  loop: the native diag sink allocates when it records a report (on the
  device `reportDiag` queues with zero timeout). A real-time-loop case covers
  the steady state.

**Independent review (PR #160, user decisions 2026-12-04):** a fresh
reviewer checked the PR against the wire contract, the design and the plan.
No wire change; fixed in this PR:
- **Armed implies cyclic (safety rule, the user's decision):** an ARM could
  race a session restart (the core checks `LinkDown` before the node raises
  it), and the engine then ran HELLO, CONFIGURE and START armed. Now armed
  while not cyclic reports `LinkLost` at every poll, and CONFIGURE, START and
  the switch run only disarmed: a HELLO answered armed waits for the disarm,
  a CONFIGURE or START answered (or a switch due) armed holds the link down
  and starts over. Design §6.3 records it.
- A `Pending` exchange is polled again each tick and no new one starts until
  it ends (its late reply is discarded), so a bus that retires transactions
  in `poll` (5c's `bus.spi`) cannot jam the node.
- Mailbox frames in replies before one echoes a new-session command are
  ignored (the aux prepared them before its mailbox reset); the peer-ack
  progress marker resets with the mailbox.
- `bus.sim`: `simChannel`/`setSimEncoder` are thread-safe for vdev's plant (a
  lock that only start, attach, detach and the destructor take, never the
  tick; a `present` atomic), and follow the next running bus.sim once the
  first is destroyed.
- Tests: a pending exchange, the ARM race, arming at every tick of a
  reconfiguration, an epoch-mismatch reply, `simChannel` from another thread
  while `present_mask` changes, and the conformance case for a stalled
  DriveLink loop (the watchdog flag). The "cut request direction" case is
  renamed: its lost link comes from the timeout (the SEQ rule rejects every
  reply), and design §6.3's rationale is corrected to match.
- Docs: `aux-link.md` ("DriveLink's side"), both READMEs and design §4.3
  (a pause keeps the session; nothing counts the gap).
Left as is: `bus.sim`'s session id repeats after 256 boots of one aux, but
two consecutive ids always differ, which is all the restart rule compares.

#### Phase 5b — Aux raw-I/O types and vdev

- **Scope:** the definitions of `actuator.aux_pwm_dir` (0x24),
  `feedback.aux_quadrature` (0x25) and `actuator.aux_servo_pwm` (0x26) with
  their diag codes (a latched `ConfigRejected`, `blocks_arm`, per design
  §4.5); their traits and aux backends on 5a's channel attach API (atomic
  slots, force bits, output and fallback pulses, the encoder's
  `SampleTiming::Measured` and `fresh` false on a lost cycle, encoder count
  continuity across an aux reset, §4.6); registering them in the firmware's
  `kModuleTypes` (they run only once 5c brings a bus); native tests running
  the Phase 3 suites on the aux instantiations; vdev registering `bus.sim`,
  `link.aux` and the aux types (with a simple plant so an aux motor moves
  its encoder), CTest cases in the host suite (add, configure and arm aux
  instances; `LinkDown` without an aux; aux types by name in the CLI and the
  Tune page), an aux case in the agent integration tests and the `ros`
  check where they use vdev; host code that filters by type name checked.
- **From 5a:** the channel attach API is `mod_aux_link::Node`
  (`queryInterface(kNodeInterface)` on the `node` ref) and its engine's
  `addChannel(config, owner)` in the aux type's `start()`, the atomic slots
  `setDuty`, `setServo` and `setForced` (every motor starts forced), and
  `reading(channel)` (count, sample time on DriveLink's clock, `fresh`,
  `fault`) and `channelResult(channel)` in the loop. A node with no channels
  runs on the empty image, so adding the first aux type changes nothing
  else. vdev builds `bus.sim` from `mod_bus/src/sim/` with
  `drivelink::aux_common` (add `aux_controller` to `host-win`'s inputs), sets
  `core_os::native::setFirmwareVersion` to the repo VERSION (or leaves both
  sides at 0.0.0), and drives its plant through `simChannel()` and
  `setSimEncoder()`. The core destroys instances in layout order: an aux
  type never calls its node from its destructor.
- **Gate:** `gen native fw fw-nolog host-win aux-native agent ros` (`ros`
  left to CI if the PC can't run it).

Next: Phase 5b is in review (PR #163). 5c starts from `aux_controller` and needs nothing from it.

**Decisions (user, 2026-12-04):**

- `ConfigRejected` (latched, `blocks_arm`) is raised and cleared by the aux
  backends in a new seam hook, `poll()` on `PwmDirOutput`,
  `QuadratureCounter` and `ServoOutput` (a no-op by default), which the
  shared logic calls once per tick from the loop.
- Tests: the aux backends against the engine rig, then a Core with `bus.sim`
  re-runs the cases that matter end to end; the shared logic itself stays
  covered by the Phase 3 trait tests (no templating of the old suites).
- Host: a new `host/test/aux_smoke.py`, CTest `host-aux`, built like
  `servo_smoke.py`; `motor_smoke.py` is unchanged.
- Agent and ROS: one small aux scenario each (the agent integration test; a
  ROS harness variant whose wheel joints are the aux types).
- vdev's plant: on each simulated aux the k-th encoder channel follows the
  k-th motor channel (a first-order lag, a plant thread at 1 kHz);
  `SimChannelState` gains the channel class.
- Encoder continuity (design §4.6): `QuadratureSample::restart` tells the
  shared logic to rebase the estimator on that sample; the aux backend keeps
  the count offset.
- No bare-board check: on the device only GetTypes and the descriptor hash
  change (no `link.aux` until 5c); 5c's bare-board checks include the aux
  types.

**Files:** `protocol/defs/actuator.aux_pwm_dir.yaml`,
`feedback.aux_quadrature.yaml`, `actuator.aux_servo_pwm.yaml`,
`diag_codes.yaml` and the generated outputs; `mod_motor` and `mod_servo`
(the `poll()` hook, `QuadratureSample::restart`, READMEs);
`mod_aux_link` (the engine's separate servo output and fallback setters, the
three aux backends and types, README); `mod_bus/src/sim/` (the channel
class); `firmware/main/` (`kModuleTypes`); `firmware/test/native/`
(`test_aux_types.cpp`, `test_aux_types_module.cpp`); `host/vdev/` (types,
plant, CMake, README); `tools/validate.py` (`aux_controller` in
`host-win`'s inputs); `host/test/aux_smoke.py` and its CTest;
`host/gui/tests/test_tune.cpp`; `host/agent/test/agent_integration.py`;
`host/ros/drivelink_hardware/test/`; docs (design §4.2/§4.6, the 5c scope).

**Steps:**

- [x] 1. Record this plan; status rows 5a `merged`, 5b `in progress`.
- [x] 2. Definitions: the three types (0x24, 0x25, 0x26) with their twins'
  item ids and names, aux pin params as plain u8 (0xFF unset), a required
  `node` ref (`ref: link`); diag codes `InitFailed`, `DriverFault` or
  `ReadFailed`, `ConfigInvalid` (servo) and `ConfigRejected`; run
  `python tools/gen/gen.py`. Tests: `gen` clean.
- [x] 3. Seams: `poll()` on the three backends, called by the shared logic
  each tick; `QuadratureSample::restart` rebases the estimator; the engine's
  servo slot set by separate output and fallback setters (a monitor `stop()`
  and a loop `setFallback()` must not undo each other); `bus.sim`'s
  `SimChannelState::cls`. Tests: the shared-logic suites (poll each tick,
  restart), the engine tests.
- [x] 4. The aux backends and types in `mod_aux_link`: `open` binds the
  node ref and the pins and adds the channel; motor (duty slot, force bit,
  fault as a write error), encoder (measured timing, `fresh` false on a lost
  cycle, the count continued across an aux reset), servo (ticks to µs,
  output and fallback), `ConfigRejected` in `poll()`. Tests
  (`test_aux_types.cpp`): each backend against the engine rig.
- [x] 5. Core tests with `bus.sim` (`test_aux_types_module.cpp`): force
  follows arm, disarm and the monitor stop (a stalled loop too); duty cap and
  reversal on the wire; servo output and `hold_park` fallback reach the sim
  aux; measured dt, `fresh` false on a lost cycle; count continuity across an
  aux reset; `ConfigRejected`; `cascade_pid` closing a loop through the aux
  types. Register the types in the firmware's `kModuleTypes`.
- [x] 6. vdev: register `bus.sim`, `link.aux` and the aux types; the plant;
  `aux_controller` in `host-win`'s inputs; vdev README.
- [x] 7. Host: `aux_smoke.py` (CTest `host-aux`: add the layout, reach
  cyclic, arm, the encoder follows the motor, the servo pulse, `present_mask`
  cleared gives `LinkLost` then `LinkDown` blocks ARM, restore); a
  `test_tune` case with the aux type names; the agent scenario; the ROS
  harness variant.
- [x] 8. Docs: READMEs, design §4.2/§4.6, the 5c scope.
- [x] 9. Gate: `python tools/validate.py --only gen native aux-native fw
  fw-nolog host-win agent ros`, zero warnings (`agent` and `ros` ran
  through WSL).
- [x] 10. Status, handoff, PR into `aux_controller`.

**Exit criteria:** the aux types run end to end on `bus.sim` in the native
tests and in vdev, `host-aux` passes, the gate is green with zero warnings.
Size estimate: 3300–3700 changed lines.

**Deviations and additions while building (2026-12-04):**

- The engine exposes each channel's fault bit atomically (`channelFault`):
  the servo logic's `stop()` and `writeDuty()` run on the monitor, so the
  backends can't read the loop's readings there. Force bits and servo slots
  are sequentially consistent, as the shared logic's stop epochs need.
- `Node::lifetime()`: the core destroys instances in layout order, so the
  node goes before its aux instances, and the servo logic stops its output
  from its destructor; each backend checks the flag before touching the
  engine.
- The encoder backend treats a new epoch like an aux reset (aux_common does
  not promise a count survives a reopened channel), design §4.6.
- The native recording diag sink preallocates 4096 reports: the node's
  `AuxReset` record from a real-time tick allocated (and failed the guard)
  when the aux type tests ran alone.
- vdev links the shared motor logic for the aux types, so it also has
  stubs for the local motor factories (`src/motor_hw_sim.cpp`); it still
  does not register the local types.
- `aux_controller/common` joined the inputs of every host check that builds
  vdev (`host-win`, `installer`, `host-linux`, `agent`, `deb`, `apt-repo`,
  `ros`, `ros-jazzy`, `ros-deb-install`), and the checks table in
  `docs/development.md`.
- Signals are read through a subscription group in the host and agent
  tests (`get` reads params only).

**Independent review (PR #163, user decision 2026-12-04: fix all):** a fresh
reviewer found no safety hole (force bit against a racing release, the servo
halves, destruction order, count continuity). No wire change; fixed in this
PR:
- The engine clears its fault bits (`channelFault`, the readings' `fault`)
  when the session restarts or holds: a fault belongs to its session, and a
  stale `DriverFault` or `ReadFailed` no longer outlives an outage (`LinkDown`
  blocks ARM meanwhile either way).
- `core_os::lockFreeAtomic` checks for the engine's atomics.
- A `restart` sample re-primes the estimator (velocity 0), as design §4.6
  says, instead of keeping the old velocity for a tick.
- Tests: the encoder count continues across a new configuration without a
  reboot (epoch only); the fault bits clear on an aux reset.
- vdev plant: a resynced wheel starts at rest; an encoder channel the aux
  closed keeps its motor, so later pairings don't shift.
- Two wrong comments.
Left as they are (low risk): the timing margins of the native velocity-loop
test and ROS `IntegrationAux` (CI will show), the agent scenario reading a
missing `LinkDown` entry as not cyclic, the 4096-report reserve.

#### Phase 5c — SPI and I2C buses on the device

Next: Phase 5c is complete and in review. The deferred bare-board smoke is
picked up at the start of Phase 7.

- **Scope:** the definitions of `bus.spi` (0x40) and `bus.i2c` (0x41) and
  their diag codes; their IDF implementations in `mod_bus/src/idf/` as in the
  Phase 5 scope above (zero-timeout queue/fetch and the CS-edge start on
  SPI; bounded blocking transfers, the timeout of at least two ticks, call
  time + 33 µs, recovery and bus re-creation on I2C; `BusFault`,
  `BusRecovered`); the shared I2C port pool with `imu.bno055`; the bus
  budget against the loop's measured run time (`BusOverloaded`); BOOT0 held
  low; registering `link.aux`, `bus.spi` and `bus.i2c` in
  `kModuleTypes`; native tests for the pure parts (estimate, budget, pool).
- **From 5a:** the IDF NRST seam is built (`mod_aux_link/src/idf/`,
  open-drain, held released). A `link.aux` object is about 4.8 KiB (the
  engine holds the decoded HELLO, the CONFIGURE request and the mailbox
  endpoint), above the core's flat `kModuleRamBytes` (1536): raise it, or
  count the type apart, when registering it. `bus.sim` estimates an exchange
  as SPI at 10 MHz + 26 µs and I2C at 400 kHz (nine bits a byte plus the
  addresses and starts) + 33 µs; Phase 2 measured the real I2C fixed cost
  at 100–130 µs over the bit estimate, so `bus.i2c` uses that. The node sends its two records from the loop with `reportDiag`
  (an ESP_LOG line, capped at one per second per code): check the tick cost
  of one on the bench.
- **From 5b:** the aux types are registered in `kModuleTypes` and fail start
  on the device (stage 2) until `link.aux` is; with it they run on a node.
  Their objects are small (well under `kModuleRamBytes`). The native
  recording diag sink preallocates its reports, so a Core test may run the
  node on a real-time loop and still expect its records.
- **Gate:** `gen native fw fw-nolog host-win aux-native` and the bare-board
  checks with no aux attached (instances run, `LinkDown` blocks ARM, the bus
  budget check, add/save/reload), with an aux type on the node among the
  instances (5b had no bare-board check: on the device only GetTypes and the
  descriptor hash changed).

**Approved decisions (2026-12-04).** Measure the current tick immediately
before end-of-tick exchanges while retaining total runtime for overruns.
Allow each module type to supply its RAM allowance, keeping the existing
default for other types. Use a CLI smoke script that restores the saved
layout even if a check fails. One PR, estimated at 2,800–3,700 changed lines
excluding generated outputs.

**Steps and acceptance:**

- [x] Add the two bus definitions, regenerate, and implement shared timing,
  loop budget and RAM admission. Cover the 50% boundary, budget recovery,
  timing estimates and the new RAM allowances in native tests.
- [x] Implement SPI and I2C in `mod_bus/src/idf/` and register both and
  `link.aux` in main. Test port ownership, failed-start cleanup and
  multi-node recovery natively. Use the existing transport conformance
  suites. The I2C estimate uses 130 µs fixed overhead, and the synchronous driver
  combines NACK, timeout and arbitration loss in the aborted counter.
- [x] Add the CLI bare-board smoke and update the affected READMEs. Dry-run
  restoration with an injected failure after save and reboot.
- [x] Run `gen native fw fw-nolog host-win aux-native` with zero warnings,
  plus `guide` for its generated module and diagnostics reference.
  On the approved bench verify both buses and a dependent aux type,
  `LinkDown` ARM refusal, overload rise/clear, save and reboot, and layout
  restoration. Ask before driving GPIOs. Record available bench evidence
  and defer blocked hardware checks to Phase 7 with their criteria. Link
  diagnostic record timing with a responding aux goes to Phase 7.
- [x] Record the handoff and open the PR into `aux_controller`.


**Results (2026-12-04).** All seven local checks passed at `6665155`.
The firmware and no-log builds emitted no warnings. The Windows host passed
with the Qt configure warning about the existing QML output directory for
`drivelink_gui_style`. Both firmware builds enable the SPI master ISR in
IRAM; the normal ELF also places the CS callback and its clock in IRAM.
The CLI script's layout selection and failure cleanup were checked offline.
COM3 was present, and confirmation of the bare wiring and permission to
flash and drive the GPIOs were pending. The bare-board run and stack marks
move to Phase 7 before wiring the aux. The hardware checklist gives the
pass criteria. No aux link frame format or arming policy changed.

**Independent review follow-up (PR #165, approved 2026-12-04).**

Next: Review the updated PR #165. Phase 7 picks up the bench checks.

- [x] Bound the I2C reply window after abort or clear (250 ms or three
  periods, whichever is longer). Ignore stale replies and empty evidence;
  malformed-only replies can trigger a rate-limited re-creation.
- [x] Keep the port claim while releasing IDF and clearing stuck lines with
  bounded open-drain clocks and STOP. Reopen only on a released bus and
  carry pulse/held-line verification into Phase 7.
- [x] Keep the 50% threshold and ARM-blocking semantics. Raise immediately,
  clear after one second of in-budget ticks, and keep sampling while armed.
- [x] Cover recovery, failed setup, SPI edge matching and pending teardown,
  and end-of-tick timing with native checks.
- [x] Make the bare-board smoke run per transport, persist original settings,
  verify the sole ARM blocker, and test partial failure and cleanup offline.
- [x] Run the seven local checks and update the existing PR.

The seven-check gate passed at `f71b205`. The normal firmware, guide, and
aux-native checks reused results for unchanged inputs. The Windows host
check ran the four offline recovery cases, the integration suite, and the
installed consumer smoke. Firmware builds were warning-free. Windows host
configuration still emitted the Qt QML style output-directory warning.
Phase 7 has the GPIO waveform and two-node recovery pass criteria.

### Phase 6 — ESP32-S3 aux target

- **Scope:** `aux_controller/targets/esp32s3/`, an ESP-IDF project on the
  Phase 4 common code (Phase 4a builds `aux_controller/common/` only as a
  plain CMake library; this phase adds its ESP-IDF component registration,
  as `protocol/CMakeLists.txt` has, and implements its `Hal` and board
  file): the **SPI slave** (DMA sized from `PreparedReply::rx_capacity` with
  TX zero-filled past `tx.size()` so unexpected packed transfers and START
  layout switches never truncate RX, NSS exchange-start, the packed mailbox
  reply) and the **register-level I2C slave** grown from the
  Phase 2 spike's `i2c_ll_slave.cpp` (its own ISR, the reply preloaded, a
  peripheral reset and reconfigure after every STOP of a transfer that
  touched it, ISR and task state under one spinlock, no `Hist` or other
  flash code in the ISR, the
  first-request-byte exchange start with its sanity check and fallback,
  design §5.6, SCL-low release),
  MCPWM/PCNT/LEDC HAL, driver enable, the S3 pin table, board files for an
  SPI board and an I2C board with address straps, USB flashing. The phase adds
  the `aux-s3` check (zero-warning `idf.py build`, its scoped inputs) and its
  CI job in the ESP-IDF container; `tools/version.py` covers the aux build.
  The phase deletes the Phase 2 spike (`firmware/test/aux_link_spike/`) once
  the S3 target covers its drivers, and moves anything still useful from its
  runner into the Phase 7 bench scripts.
- **Gate:** `python tools/validate.py full` (a new check), which includes
  `aux-s3` and `aux-native`.

Next: Phase 6 is complete and in review. Phase 7 picks up the bench bring-up.

**Approved decisions (2026-12-04).**

- **HAL:** the aux `Hal` is a thin layer over the firmware's `motor_hal`
  (MCPWM, 6 motors), `rotary_encoder_hal` (PCNT, 4 units, glitch filter) and
  `servo_hal` (LEDC, 8 channels on 4 shared-frequency timers), pulled in as
  IDF components; their pools match the S3 board's. `hal.hpp` and the common
  README change their rule: opens and closes run in the link task and may
  allocate; writes and reads never allocate or block.
- **Boards:** a Kconfig choice picks the board file (SPI by default, I2C
  through an sdkconfig fragment). `aux-s3` runs two zero-warning
  `idf.py build`s, the I2C one in its own build directory (like `fw-nolog`).
  Both board files get a native test in `aux-native` (`checkBoard`, node ids
  per strap combination, pins inside the S3 module pins).
- **Pins:** as DriveLink's Phase 5c bench wiring: the SPI slave on the FSPI
  IOMUX pins GPIO10–13, the I2C slave on GPIO4/5 (I2C0). Both board files
  keep both buses' pins out of the pin table, so Phase 7 can wire both buses
  at once and reflash to switch. The I2C board has two address straps; both
  boards one driver-enable GPIO. The pin table is `core/gpio_policy.hpp`'s
  module pins less the reserved ones and the RGB LED pin; strapping pins 0,
  3, 45 and 46 are flagged unsafe at reset.
- **Tasks:** one link task (core 1) makes every `LinkSlave` and `Hal` call.
  The ISRs only capture timestamps and FIFO bytes and notify it; a 1 kHz
  `esp_timer` notifies it for `poll()`. Each driver keeps its ISR-task state
  under one spinlock.
- **Console:** a boot log (board check, node id, session id, version) and a
  low-priority task printing the link and driver counters every 5 s
  (Kconfig switch). Nothing is logged on the link path.
- **Spike:** deleted whole. The Phase 7 scope names the last commit with
  `run_spike.py` (its serial helper and wire check) for the bench scripts.
- **Bench:** a flash-and-boot smoke of both builds on the spare devkit
  (asked before flashing), logged in the hardware log.
- One PR, about 2,900–3,400 changed lines without the ~3,900 deleted spike
  lines.

**Steps and acceptance:**

- [x] Record the plan; Phase 6 in progress.
- [x] IDF component registration for `aux_controller/common`, the amended
  `Hal` rule, the project skeleton (CMake, sdkconfig defaults and the I2C
  fragment, Kconfig board choice, identity and boot log) and both board
  files. Native tests: both boards pass `checkBoard`, node ids for every
  strap combination, every pin inside `kEsp32s3ModulePins`.
- [x] The S3 `Hal` over the firmware HALs, the driver enable and the strap
  reads.
- [x] The SPI slave (DMA sized from `rx_capacity`, TX zero-filled, NSS edge
  start, packed mailbox reply), the link task and the 1 kHz poll timer.
  Native tests for the pure NSS edge matching.
- [x] The register-level I2C slave from the spike (own IRAM ISR, preloaded
  reply, reset after every STOP of a transfer that touched it, other STOPs
  ignored, SCL-low release). Native tests for the pure exchange-start
  estimate (first byte minus two byte times, checked against the request's
  bit time ±25 %, else request end minus bit time).
- [x] The stats task, the target README, the `aux-s3` check, its CI job,
  `tools/version.py` and the validate tests, and the docs.
- [x] Delete the spike; edit the Phase 7 scope.
- [x] Gate: `python tools/validate.py full`, zero warnings.
- [x] Bench: both builds boot on the spare devkit, the board check passes,
  the node id matches the straps, the session id changes per boot, no
  channel output is driven. Logged in the hardware log.
- [x] Handoff and the PR into `aux_controller`.

**Results (2026-12-05).** The gate (`full`) passed 16 of 19 checks with zero
warnings; `ros-jazzy`, `ros-deb` and `ros-deb-install` were unavailable
(Docker not running) and are left to CI. `guide` first failed for want of
the worktree's `build/guide-venv`, then passed. The ISRs and their helpers
link into IRAM and no `i2c_ll_*` function is emitted out of line. Both
builds booted on the COM5 devkit; the stats task's 3 KiB stack left 940
bytes free, so it has 4 KiB (1960 free).

**Deviations from the plan.**

- Steps 2 to 5 landed as two commits: the pure parts (with every native
  test, including the SPI and I2C helpers) and then the whole IDF project
  with the `aux-s3` check, as the app needs every driver to link.
- The link task is on the task watchdog with `CONFIG_ESP_TASK_WDT_PANIC`:
  a hung task resets the aux, which puts every output back to its reset
  state. It adds a protection and changes no safety rule.
- The console is UART0 on the devkit's CH343 (COM5), which also flashes it;
  the partition table is IDF's single app (the S3 aux has no bootloader of
  ours, design §13).
- The I2C reload no longer busy-waits for an idle bus as the spike did: the
  link task retries on its next wake and forces the reset after 20 ms, so
  `poll()` keeps running.
- On SPI a reply `poll()` rebuilds between exchanges can't replace the
  queued one (`stale_reply`); the next exchange carries it.
- `native` no longer lists all of `aux_controller` as an input, only
  `common/` and `test/support/`, so the S3 target and the aux tests don't
  select it; `aux-native` reads `core/gpio_policy.hpp`.

**Independent review (after the merge of PR #167, user decisions
2026-12-05: fix all nine in a follow-up PR).** A fresh reviewer found no
blocker; the IRAM placement, the HAL's safety order, both drivers' state
machines and the CI wiring held. Fixed:

- [x] **A hung link task (safety, user's choice of fix):** the link's
  watchdog is polled only by the link task, and the task watchdog's default
  5 s let a motor keep its duty that long. It is 1 s now (the minimum, the
  longest CONFIGURE timeout); no separate stop path.
- [x] **START stalls:** the firmware HALs' INFO line per channel open/close
  cost ~10 ms each of the link task on the UART console, past the ~9 ms
  automatic timeout at 1 kHz, so the aux watchdog would trip and latch at
  every START. `app_main` sets every log tag to WARN after its boot lines.
- [x] **Reversal rule across a long idle (aux common, user's choice of
  fix):** a first drive or reversal 36–71 min after the output's last zero
  read as "not yet" (spans of 2^31 µs or more) until the clock wrapped, up
  to ~35 more minutes off. `ChannelBank::poll` latches a motor's zero as
  settled once its period has passed; every new zero clears it. The rule is
  unchanged. Native tests idle 40 min and fail without the latch.
- [x] I2C `leftover` counted nearly every reload (filler stays in the FIFO);
  it now counts a reply the master didn't read whole.
- [x] The I2C task read the request count outside the lock, so a request
  could be handed over twice; it reads both under the lock.
- [x] Comments on the interrupts' cores (SPI's NSS edges run on core 0); the
  driver enable floats until the HAL drives it, so a board needs a
  pull-down (README, board file); the devkit pool test now checks each
  pool's edge; CI's `release` needs `aux-s3`.

### Phase 7 — Two-devkit HIL (first bring-up)

Next: Review the Phase 7 PR. The two-devkit gate passed, including the
unloaded SPI ROS check in WSL. Both boards are restored to the recorded
bench state.

**Agreed plan (2026-12-05).** One PR into `aux_controller`, estimated at
1,000–1,500 changed lines before bring-up fixes. Use a scripted runner with
operator checkpoints and machine-readable evidence.

**Scope update (2026-12-06).** Phase 7 uses two bare S3 devkits and
jumpers. The SPI gate remains 10 MHz at 1 kHz. For I2C, require the
same 10,000 clean exchanges and no overruns on the matched 100 kHz /
50 Hz jumper-only profile. Keep the failed 400 kHz / 100 Hz result
visible and defer the nominal retest with external pull-ups. Move the
digital waveform and controlled-fault work to [Phase 12](#phase-12--three-microcontroller-hil).
Keep tests that require a powered actuator or other test equipment in
the [equipment-dependent follow-up](../hardware-checklist.md#aux-equipment-dependent-follow-up).

- [x] Add the runner, report and recovery handling, and exercise them with
  fixtures. Reuse Phase 5c layout recovery and the aux smoke's device helpers.
- [x] Run the local gate (`gen`, `native`, `host-win`), build normal DriveLink
  firmware and both S3 aux variants, and validate any bring-up fixes by area.
- [x] Confirm GPIO isolation for Phase 5c and run the bare-board smoke
  first. COM4 subsequently captured the required main and loop stacks
  during a repeat with the harness isolated.
- [x] Confirm the two-board harness. Run the SPI steady, reset, fault,
  MOSI interruption and WSL agent checks on the production images.
- [x] Confirm both I2C straps and collect the two-board I2C baseline,
  request interruption, held-line and missing-response observations.
- [x] Record the production I2C jumpers-only 400 kHz failure, both
  transport watchdog latches, and the unloaded servo pad checks on SPI
  and on matched-rate I2C. The I2C armed aux-reset interlock already
  passed at 100 kHz / 50 Hz.
- [x] Compare the saved device-side diagnostic captures with their
  same-board, same-build HELLO baselines. At SPI the HELLO maximum was
  595 µs, with reset and refusal record ticks of 669 and 852 µs. At
  I2C the values were 3,014, 1,487 and 1,757 µs. Both buses stayed
  within the loop budget and recorded the correct arguments and rate cap.
- [x] Run the 10,000-clean-exchange I2C window at 100 kHz / 50 Hz and
  repeat the absent-peer baseline for each strap. Require zero
  unexpected losses or loop overruns in the steady window, and a
  healthy cyclic node with zero losses, absent-address aborts and
  zero reopens in each peer window.
- [x] Run the unloaded SPI ROS state, zero-command and teardown check
  in WSL. Restore the saved layout and return COM3 to Windows and COM5
  to production SPI.
- [x] Log the results and open the Phase 7 PR after the two-devkit
  gate passes.

The offline bench fixtures and `gen`, `native`, `host-win`, `fw` and
`aux-s3` passed at `83365a6`. The Windows host suite includes the Phase 7
fixtures. On 2026-12-06, board runs exposed runner bugs in the pending/live
SET batches, subscription reads, command streaming and restoration with
a disarming fault latched. The fixes have 17 passing offline fixtures.
The Windows gate passed at `f9def5d` and the final restoration change
passed `gen`, `native` and both bench CTest fixture suites. The final
`gen native host-win` run passed at `4a6bdc8`. See the
[hardware log](../hardware-log.md) for measured results and the scope of
the two-board digital probes.

- Before attaching the aux, run the deferred [Phase 5c bare-board smoke](../hardware-checklist.md#spi-and-i2c-bare-board-smoke-phase-5c) and record
  loop timing and stack marks on normal firmware.

- **Scope:** DriveLink and the S3 aux with both bus harnesses connected.
  Use one transport per COM5 image. Check steady traffic, device-side
  diagnostic costs, disarmed reset, armed link loss, request interruption,
  the watchdog latch, unloaded output levels, address straps in separate
  boots, held-line recovery counters, WSL agent and unloaded SPI ROS.
  Use the [hardware checklist](../hardware-checklist.md) for pass criteria.
- **From Phase 6:** the aux is `aux_controller/targets/esp32s3`
  ([README](../../aux_controller/targets/esp32s3/README.md)) on the COM5
  devkit, flashed per board file (SPI: node id 0 on GPIO 10-13; I2C: 0x28
  plus straps on GPIO 15/16, SDA 4 / SCL 5; driver enable GPIO 14). Its
  console prints the link and driver counters every 5 s (UART0, 115200).
  Match DriveLink's `bus.i2c` `clock_hz` to the I2C build's assumed
  clock so the aux estimates exchange start at the correct rate.
  The Phase 2 runner's serial helper (CH343 DTR/RTS handling, JSON-lines
  reads) and wire check are at
  [`run_spike.py`](https://github.com/taruntom1/drivelink_v2/blob/edd374eefc2ac45ae1171ba26bca6c54be4be4a7/firmware/test/aux_link_spike/run_spike.py)
  (the spike was deleted in Phase 6): lift them into the bench scripts.
  Record I2C `start_fallback` and `busy_timeouts`, the link task's
  longest service and free stack above 1 KiB on both aux tasks.
- **Gate:** pass the two-devkit checklist above and the validation rows
  for bring-up fixes. Phase 12 and equipment-dependent checks have their
  own recorded acceptance criteria.

### Phase 8 — Closed-loop motor

  Next: Run the disarmed stack and transport checks when COM3 responds.

- **Decisions (2026-12-06):** Split into 8a (wire), 8b (aux runtime
  and timing) and 8c (DriveLink, host and powered bench). Bump the aux link
  to v2 on both peers. Keep the existing core PARAM SET reply and have Tune,
  Identify and testgen wait for the latest gains to be acknowledged. The
  powered setup is unavailable. Retain the 8c powered gate and its pass
  criteria in the hardware checklist. The unloaded 8a bench is approved
  for the Phase 7 pins and disarmed layouts after verifying the bench state.
- **Scope:**
  - the **closed-loop channel class** in `protocol/`: its CONFIGURE record,
    cyclic command (mode, active setpoint, command counter) and state (basic
    or full telemetry), and its mailbox messages (gains and limits with
    acknowledgement, `reset_integrators`); both peers move to aux link v2;
  - the **aux closed-loop channel** in `aux_controller/common/` on the Phase 3
    `cascade` and `velocity_estimator` libraries (`cascade::Cascade::step`
    with `fresh` from the command counter), run from its own timer at `control_hz`,
    with the stop and fresh-command rules of design §9.4, and the timer in
    the S3 target;
  - **`controller.aux_cascade_pid`** on DriveLink: definition with the same
    items as `controller.cascade_pid` (names, flags, units and ranges, a
    native test comparing the two definitions; full telemetry includes the
    `*.integrator` signals), the **emergency-stop flag** from Phase 3 set on
    it (`emergency_stop: true` in its YAML; a native test that a watchdog
    disarm sets its force bit), the
    command counter from input receipts, mailbox params with "params
    pending" and resend after an aux reset, Tune, Identify and testgen
    waiting while "params pending" is set, the `telemetry`
    levels; no feedback interface (design §13);
  - vdev support with CTest cases (the Tune page, identify and testgen on an
    aux controller by item name), an aux controller case in the agent and
    `ros` tests where they use vdev, and conformance cases for the new class;
  - bench checks on the S3 on SPI and I2C: step responses against the same
    motor under local `controller.cascade_pid`, mode switches, gain changes
    while running, watchdog trip and link loss while moving, Tune page and
    ROS by name.
- **Gate:** `gen native fw fw-nolog host-win aux-native aux-s3`, plus `agent`
  and `ros` for their new cases (left to CI if the PC can't run `ros`), and
  the disarmed bench checks. Phase 12 owns the powered gate.

#### 8a — Wire codecs

Estimated 1,400–1,900 changed lines (code, tests and docs).

- [x] Define the class and v2 framing in `protocol/aux_link`. Encode mixed
  CONFIGURE and cyclic images, command freshness counters and basic/full
  telemetry. Bound frames and account for packed SPI and I2C geometry. Add
  wire round-trip, exact-byte, malformed and maximum-size tests.
- [x] Encode the gain/limit and integrator-reset transactions with an epoch,
  channel and operation token echoed on acknowledgement. Verify message
  lengths, malformed fields and unchanged outputs on failed decode.
  Update `docs/protocol/aux-link.md` and the relevant design sections.
- [x] Guard the new class in existing endpoints until 8b, verify v1 refusal
  and raw-I/O operation on v2. Run `gen native fw fw-nolog host-win
  aux-native aux-s3`, and the Phase 7 disarmed steady test on SPI and
  matched-rate I2C if the verified bare boards are available. Restore the
  original images and layout. Exit with v2 documented, both targets built
  and the old channels checked on each transport.

The seven local software checks passed at `3c96d29`. The disarmed two-devkit
SPI and I2C regression passed. The first I2C window lost two exchanges and
the repeat at the same settings was clean. Both original images and the
saved layout were restored. See the [bench log](../hardware-log.md).

#### 8b — Aux runtime and timing

  Next: Phase 8b is done (in review).

Implement resource validation and the shared cascade and encoder estimator
in aux common. Bind the S3 control timer and the DriveLink link engine.
Verify the approved design's fresh-command and stop rules, gain
acknowledgements and retries, reset and reversal in native SPI/I2C
conformance. Exit with validated endpoints, the aux software and firmware
gate passing, and both S3 profiles built.

  **Decisions (2026-12-06)**

  - Independent per-channel rates, initially 125–1000 Hz on S3. A timer
    wakes the existing link task at the earliest deadline. The task keeps
    sole ownership of the link and HAL. Preserve the existing wire messages,
    watchdog, reversal and force rules.
  - Approved flashing COM3 and COM5 and running the disarmed Phase 7
    regression on both buses with the jumper harness in place, unloaded
    outputs and the driver supply off. Restore both images and the saved
    layout afterwards. Phase 8c retains the powered gate.
  - A lost cyclic frame can hide a pre-transition counter from the aux.
    Continue with the acknowledged boundary frame for arm and mode changes.
    Use the existing cyclic SEQ echo and hold the latest post-boundary input
    until acknowledgement. The arm boundary carries the force bit.

  **Implementation checklist** (estimated 2400–3300 changed lines)

  - [x] In aux common, validate motor and encoder resources atomically, run
    the shared cascade and estimator on measured control intervals, and use
    the existing output safety path. Cover allocation, rate, freshness,
    reversal, force and watchdog behavior with the native fake HAL.
  - [x] Connect gain staging, live gains and reset transactions to
    `LinkSlave` and `AuxLinkEngine`. Check acknowledgements, duplicate
    requests, reconfiguration, session reset and basic/full telemetry in
    native SPI and I2C conformance.
  - [x] Connect the S3 timer and timing counters. Verify multiple rates
    and timing boundaries with native tests. Update the common, node,
    target and wire references for the behavior implemented.
  - [x] Verify command freshness when a pre-transition setpoint or boundary
    frame is lost on either transport.
  - [x] Pass zero-warning `gen native fw fw-nolog host-win aux-native aux-s3`
    including both S3 builds. Run the disarmed two-devkit SPI and I2C
    regressions, restore the boards and layout, and log the results.

  The seven local checks passed at `f53ed67`. The first I2C window had
  three losses and the repeat passed on the same firmware. Both images
  and the saved layout were restored. See the [hardware log](../hardware-log.md).

#### 8c — DriveLink and host integration

Next: Run the follow-up disarmed stack and transport checks when COM3 responds.
Powered acceptance moves to Phase 12.

**Decisions (2026-12-06).** Reconfigure the control rate and telemetry while
disarmed. Tune, Identify and CLI testgen use a read-only `params_ready`
action discovered by name. Keep the PARAM SET reply at local acceptance.
If the powered setup remains unavailable, open a draft PR into
`aux_controller` and leave the powered gate pending for completion before
merge. The operator confirmed the bare harness and approved the disarmed
COM3/COM5 run with GPIO 1/2/6/7, the driver supply off, and restoration of
both images and the saved layout.

**Implementation checklist** (estimated 3,100–3,800 changed lines)

- [x] Define the controller and diagnostics in `protocol/defs/`, generate
  descriptors and register its `mod_aux_link` factory in firmware and vdev.
  Use the active input's receipt after ARM or the mode boundary to advance
  the command counter. Bind gain snapshots, reset acknowledgements, state
  and emergency force. Cover descriptor parity, reconfiguration, lost
  frames and watchdog force in firmware native tests.
- [x] Simulate control deadlines between bus exchanges in `mod_bus` and
  couple the motor and encoder on the same channel in `host/vdev`. Extend
  native SPI and I2C conformance, the host vdev smoke, the agent scenario
  and ROS integration.
- [x] Share gain readiness handling across `host/libdrivelink`, CLI testgen
  and the GUI Tune and Identify start paths. Verify delayed acknowledgement,
  timeout and cancellation with the vdev host and GUI tests. Update the
  firmware, host and vdev references.
- [x] Pass `gen native fw fw-nolog host-win aux-native aux-s3 agent ros`
  with zero warnings. With operator approval verify disarmed SPI and I2C
  operation and restore the two images and saved layout. Retain the powered
  [bench criteria](../hardware-checklist.md#powered-closed-loop-acceptance-phase-12) until
  the hardware results are recorded.

The nine software checks passed at `42a01ca`. The disarmed smoke passed
on SPI at 10 MHz / 1 kHz and I2C at 100 kHz / 25 Hz, including a live
change from basic to full telemetry. Both images and the saved layout
were restored. The [hardware log](../hardware-log.md) records the run.
The Phase 8c PR merged. The powered checklist is a Phase 12 gate before promotion.

**Review follow-up decisions (2026-12-07).** Complete the software and
disarmed checks first. Give acknowledged live gain and reset requests one
control period of additional response time. Capture the DriveLink stack on
COM4 at both supported test sizes and defer powered acceptance to Phase 12,
including the F411 repeat of the powered procedure.

- [x] Move cyclic reply scratch storage into the engine. Check the ESP32-S3
  stack frames and the multi-node RAM estimate.
- [x] Verify live gains and reset retries at 2 kHz / 125 Hz, arm and mode
  boundary reply loss, and S3 timer rearming.
- [x] Repeat the raw-I/O smoke on three historical revisions with its original
  assertion. Track the separate GUI failure, and cover readiness cancellation
  and simulated output shutdown in the host tests.
- [x] Run `gen native fw fw-nolog host-win aux-native aux-s3 agent ros`.
- [ ] With operator approval, record clean 10,000-exchange SPI and I2C windows,
  aux timing and COM4 stack margins on 4096- and 3072-byte loop stacks.

**Review evidence.** Ten Windows runs per historical revision, with the
original five-sample tolerance, produced 2 velocity failures at `8e21638`,
5 at `cfa063e` and 1 at `abafac0`. One additional `cfa063e` run reached the
command watchdog during the link-loss check. Keep feeding command prefixes
when testing the independent link-loss disarm. The Windows
`multipleLoopsAndNoValueWrites` failure was separate and did not recur in
five targeted runs from the 8b tree.

Five tick captures per cutoff at `cfa063e` recorded requested and applied
duty, encoder count and velocity, motor force, link state, and loop timing.
After the first 15 ticks of each capture, the 30 Hz filter produced 112
zero-duty ticks with nonzero requested duty. Every one followed a requested
sign change while unforced and cyclic. One example went from -0.034 to
+0.229 requested duty while the indicated velocity fell from 3.01 to
0.96 rad/s and applied duty was zero. The shared motor reversal guard
produced the zero as intended. At 5 Hz the same capture procedure saw
none. Use 5 Hz in the vdev fixture and keep the original five-sample
criterion. Local traces are under `build/phase8-review/`.

The normal ESP32-S3 ELF shows 96 bytes for `processReply`, 96 bytes for
`decodeReplyIntoScratch`, and 176 bytes for the inner decoder. The review
measured 1,184, 96 and 1,200 bytes on the former path. The new path
reduces these three frames from 2,480 to 368 bytes.

All nine software checks passed in the validation run started at
`86d9f7b`. Generation and native checks, including the per-node RAM
test, passed again at `4ed3a39`. Linux CLI replay also passed with both
readiness interruptions. The [COM4 baseline](../hardware-log.md) confirmed
stack logging on the running board. COM3 did not answer, leaving the
closed-loop disarmed checks pending.

### Phase 9 — STM32F411 target

- **Scope:** `aux_controller/targets/stm32f411/`: CMake with arm-none-eabi and
  STM32 LL; the **SPI2 slave** with double-buffered DMA and NSS resync; the
  **I2C slave** (interrupt-driven, with the F4 I2C errata in mind, a timer for
  SCL-low release); timer HAL (encoders, motor PWM, servo PWM, the
  closed-loop control timer); driver enable; the F411 pin table with unsafe
  reset pins; board files for SPI and I2C. The phase adds the `aux-f411`
  check: the pinned Arm GNU Toolchain (a `tools/setup_linux.sh` profile, a
  version-checked Windows install), ST's LL and CMSIS pinned under `vendor/`
  with a notices entry, and its CI step in an existing Ubuntu job. Verify the
  open facts (AF pins, JTAG pulls, no
  Fast-mode Plus) against the datasheet and RM0383, and route the link on the
  ROM bootloader's pins (AN2606) for Phase 11. Repeat the Phase 7 and Phase 8
  disarmed bench checks on the F411 on both buses, and run **two aux on one I2C bus**
  (an S3 aux and the F411, at different addresses): both cyclic, the bus
  budget, stuck-bus recovery with both on the bus, a partial read on one
  while the other keeps its replies whole, and each aux's exchange-start
  offset against its own exchange (the Phase 2 spike had no breadboard to
  join the lines, so it could not show one slave disturbing another's
  transfer). The F411 I2C slave must start each reply at its first byte
  after a partial read (design §5.7).
- **From multi-controller planning (2026-12-10,
  [design](../multi_controller/design.md)):**
  - The F411's drivers live in the shared `firmware/platforms/stm32/`. The
    general-purpose timer is one IP on F4 and H7, so one TIM driver serves
    both: whichever of this phase and multi-controller M10 comes first
    writes it. The F411's USART, SPI and I2C are older IPs than the H7's,
    so they get drivers of their own there.
  - **Depends on** multi-controller M3 (`hwcaps` board data) and the M4
    promote (the HELLO below). Neither plan waits for the other otherwise.
  - The Arm toolchain and `vendor/` (committed untouched with
    `vendor/MANIFEST`) are added by whichever of this phase and
    multi-controller M6 lands first; the other builds on them.
  - The F411 board data is YAML in `hwcaps/boards/`, its MCU table is
    generated from ST's open pin data, and `aux_common` uses `hwcaps` for
    its board model.
  - Multi-controller M4b2 changes the aux HELLO to name the board id and
    the `hwcaps` table hash instead of carrying a pin table, and CONFIGURE
    records to carry explicit units (`kAnyUnit` goes), with one aux link
    version bump; this phase builds on that. The F411 board files name
    their units.
  - Shared timers on the F411 follow the interrupt-masked force rule of
    multi-controller D-67.
  - Check names stay `aux-f411`.
- **Gate:** CI with the `ci:full` label (a new check and toolchain), and
  `aux-f411` run once locally on Windows, plus the disarmed F411 and
  shared-bus bench checks. Repeat the powered Phase 8 procedure in Phase 12.

### Phase 10 — Aux bootloader and updates

- **Scope:**
  - **our own aux bootloader** on the F411: its own flash sectors, the link
    subset (HELLO with the bootloader flag, mailbox exchanges) on the board's
    transport, writing the app region, SHA-256 check before starting the app,
    entry by mailbox request and by NRST with a wait window; the pure part in
    `aux_controller/bootloader/` with native tests, its build in the F411
    target, and `tools/version.py` covering it;
  - the **aux-update core family** (**the next core version**, a wire change,
    asked about before it starts; the feature branch bumps it once, here):
    BEGIN, WRITE, FINISH, ABORT, STATUS; the node's background job with the
    bus handoff while disarmed, pausing every aux on that bus; `VersionMismatch`
    recovery;
  - firmware, host library, CLI, agent, GUI, ROS, vdev, the Python HIL
    reference and `docs/protocol/` changed together.
  - From multi-controller planning (2026-12-10): the bootloader's pure part
    (image checks, slot state machine) is one shared library with the
    STM32H723 main bootloader (multi-controller M9, design §8.3);
    whichever phase comes first writes it. Images carry the DriveLink app
    descriptor of multi-controller design §8.1. Multi-controller M4 also
    bumps the core version (planned as v13); whichever of the two lands
    second takes the next number.
- **Gate:** CI with the `ci:full` label (it changes the `aux-f411` build and
  `tools/version.py`), and `aux-f411` once locally on Windows; updating the
  F411 aux from the host on the bench over SPI and over I2C, including an
  interrupted update. These bench checks may be deferred.

### Phase 11 — ROM recovery

- **Scope:** DriveLink-driven recovery of an aux through the STM32 ROM
  bootloader, over **SPI (AN4286) and I2C (AN4221)**: holding every other aux
  on the bus in reset through its NRST, BOOT0 on the bus, pulsing the target's
  NRST, the ROM protocol per bus type, writing the aux bootloader and app,
  lowering BOOT0 and pulsing the target's NRST again so it boots its own
  firmware, releasing everyone. A recovery operation in the Phase 10 core
  family, without another version bump (a user decision: nothing ships
  before promote), with its host parts. Verify the ROM bootloader's I2C
  address and pins (AN2606).
- **Gate:** as Phase 10; recovering an F411 aux with an erased bootloader
  from the host on the bench over SPI and over I2C, with a second aux on the
  I2C bus held in reset. These bench checks can't be deferred.

### Phase 12 — Three-microcontroller HIL

- **Scope:** Run after Phase 11. Use the two S3 devkits as endpoints and
  the RP2350 HIL fixture ([HIL automation](../hil_automation/design.md),
  Phase E) for digital capture and fault injection. It replaced the
  STM32H723 named here before (user decision, 2026-12-10).
  Confirm the actual board's pin access and capture timing, and compare
  clean baseline runs with and without the fixture before fault trials.
  Keep the fixture firmware and repeatable host commands with the reports.
- Capture and decode cyclic and packed exchanges on SPI and I2C. Time
  I2C HELLO end to end and the last valid request to safe output levels
  and the watchdog flag. Verify the first SPI replies after the trip
  for at most one stale response. Measure unloaded servo command,
  stop and park output timing on both buses.
- On SPI, selectively drop the zero-duty frame during reversal while
  capturing PWM, DIR and enable. Require a full PWM period at zero
  before DIR changes. Verify the tripped output stays forced until
  explicit re-arm. Keep motor power off.
- On I2C, capture SDA held, SDA released during clear pulses, SCL held,
  and a controlled abort with both lines high. Verify bounded waits,
  at most nine clear pulses, STOP when permitted, and return to cyclic.
  At each strap, inject a malformed reply and capture a healthy reply
  within the same window. Check reopen suppression and retain the
  abort, clear and reopen counts and recovery times.
- **Gate:** the [Phase 12 digital evidence checklist](../hardware-checklist.md#three-microcontroller-digital-fixture-phase-12)
  and applicable validation rows. Use measured fixture resolution and
  a clean run at each chosen rate to qualify the evidence. Track the
  nominal external-pull-up retest and other equipment-dependent checks
  separately. Complete the [powered closed-loop acceptance](../hardware-checklist.md#powered-closed-loop-acceptance-phase-12)
  on the S3 and F411 before promotion. Record stack margins, control
  timing, step and mode responses, live gains, watchdog and link-loss
  output traces, and physical Tune and ROS teardown.

### Promote

- **Scope:** PR from `aux_controller` into `main` once every phase is merged,
  all CI jobs are green and deferred hardware checks are recorded. It removes
  the Phase 0 filter: the `changes` job and every job's `needs: changes` and
  `if:` gate, the `aux_controller` push trigger, the `--affected` mode, the
  `CI_JOBS` table (with its job `inputs`) and their tests
  (`AffectedTest`, `CiJobsTest`), and the notes in docs/development.md (CI,
  checks before a PR, adding a check) and the root `CLAUDE.md`. As a PR into
  `main` it runs every CI job.
- **Gate:** `main` merged into `aux_controller` first (a last sync PR), then
  `python tools/validate.py full` (a CI change) and every CI job green.
