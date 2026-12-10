---
name: multi-phase
description: Run the next phase of DriveLink's multi-controller support (plans/multi_controller/, main-controller firmware on more MCUs, starting with the STM32H723) from where the last session stopped, in the drivelink_v2 repo. Use when the user says to continue, resume or start the next multi-controller phase or sub-phase, names one (M2, M4b1 ...), or invokes /multi-phase with no other prompt. Optional argument is the phase or sub-phase id; without one, take the next phase in plans/multi_controller/status.md.
---

# Run a multi-controller phase

This file lives in the repo at `.claude/skills/multi-phase/SKILL.md` (Claude Code). `.agents/skills/multi-phase/SKILL.md` is a stub that sends Codex and Antigravity here. Edit only this file, and the stub's frontmatter if the name or description changes.

The work is planned in `plans/multi_controller/`:
- `design.md`: what gets built.
- `roadmap.md`: the phases, their scope, gate and dependencies, and the workflow.
- `status.md`: progress, handoffs and notes for later phases.
- `decisions.md`: every decision, with an id (D-n).

One session runs one phase or sub-phase. Every phase is planned with the user before any code. It ends in a PR into `main`, or into `multi_controller-v13` for the M4 sub-phases, and then the session stops. Follow these stages in order and don't skip the approval points.

## Hard rules

- PRs go into `main`. The exception is the M4 sub-phases (M4a, M4b1, M4b2, M4c), whose PRs go into `multi_controller-v13`, and the M4 promote PR into `main`. Never merge a PR, and never push to `main` directly: plan and status changes travel in the phase PR.
- Decisions are the user's. Ask with options and a recommendation:
  - Use the agent's question tool where it has one (AskUserQuestion in Claude Code), otherwise ask in chat.
  - Put the recommended option first.
  - Ask at most 4 questions per round, each standing on its own.
  - Record every answer in the phase's `phase-<id>.md`. Log a decision that changes the design in `decisions.md` with the next free id.
- Ask before changing the wire protocol or a safety rule, and before driving output pins on a board (root `CLAUDE.md`). The v13 changes in design §6 are agreed; their exact encodings are not.
- Read each `CLAUDE.md` along the path of every file before editing it. Where the repo rules and this skill differ, follow the repo rules.
- Nothing in the repo may be named `aux` (with or without an extension): Windows reserves it.
- Git in worktrees: never use a bare `git stash`; set work aside with a WIP commit.
- After the PR is open, stop. The next phase starts only when the user says so.

## 1. Orient

1. Git:
   - Run `git fetch origin`.
   - If the session sits on a branch with unrelated uncommitted work, stop and tell the user.
2. Read `plans/multi_controller/status.md` in full on `origin/main` (`git show origin/main:plans/multi_controller/status.md`). For an M4 sub-phase, read it on `origin/multi_controller-v13`. Then read the workflow in `roadmap.md`.
3. Pick the work:
   - the argument, if one was given (`M2`, `M4b1`);
   - otherwise the first phase or sub-phase that is not `merged` and whose dependencies (roadmap "Depends on") are merged. Several may qualify, since M6 and M12 can run beside other phases; then ask the user which.
   - If a dependency is `in review`, check its PR with `gh pr view <n> --json state,mergedAt`. If it merged, mark it `merged` in this phase's status update. If it is still open, stop and tell the user this phase must wait for that merge. Never stack on an open branch.
   - If the picked one is `in progress` and its branch exists on origin, resume it: read its `phase-<id>.md` (its checklist and `Next:` line) and check them against the branch's commits. Then tell the user where it stands and continue from `Next:`.
4. Branch:
   - If `multi_controller-phase-<id>` exists on origin, switch to it and pull.
   - Otherwise create it and say so: an M4 sub-phase from `origin/multi_controller-v13`, any other phase from `origin/main`.
   - For an M4 sub-phase, if `main` has moved since `multi_controller-v13` last took it, first open a sync PR that merges `origin/main` into `multi_controller-v13`, and wait for it.
   - For M4a, if `multi_controller-v13` doesn't exist yet, ask the user before cutting it from `main`. M2 and M3 must be merged first.
5. Read for the phase:
   - its section in `roadmap.md`, and the Continuity and Validation and CI sections;
   - every status note addressed to it or to "all phases", and the handoff notes of the phases it builds on, with the READMEs they link;
   - the sections of `design.md` it implements, and the decisions they cite;
   - the code, docs and `CLAUDE.md` files of the areas its scope names, enough to plan concretely: file paths, existing tests, the generator, and the validation checks in `docs/development.md`;
   - `plans/hardware-checklist.md` and `docs/bench.md` for a bench phase;
   - the unverified facts the phase relies on (design §19). Check them against primary sources (datasheet, reference manual, schematic, application notes) and record what was checked.

## 2. Plan with the user (approval point)

1. Ask the open questions for this phase in rounds, each with 2 to 4 options and a recommendation first. Cover what the scope and design leave open:
   - structure and file layout,
   - interfaces and wire encodings,
   - the test approach,
   - the gate and the bench steps,
   - anything earlier status notes flagged.

   Show what the code tells you in the question itself.
2. **Size it.** Estimate the changed lines: code, tests and docs, not generated outputs. If it is more than about 4000, propose a split into sub-phases (`M2a`, `M2b`, …) with a scope, gate and exit criteria each, and ask the user. Each sub-phase gets its own branch (`multi_controller-phase-<id>`), PR and status row; the first one's PR carries the phase plan. Re-rate the phase's difficulty and importance (the scale is in `status.md`) and give each sub-phase row its own ratings.
3. Post a short plan summary: files, steps, tests, the gate, exit criteria and the size estimate. Start building only after the user agrees.
4. Record the agreed plan in `plans/multi_controller/phase-<id>.md`, with a `Next:` line at the top naming the first step and the steps as a checklist (`- [ ]`) with their tests. Link it from the phase's section in `roadmap.md`. Add sub-phase rows to `status.md` if the phase is split, set the state to `in progress`, and commit that on the phase branch.

## 3. Build

- Keep the task list current, and implement in the order the plan gives, committing in coherent steps.
- The commit that finishes a plan step also ticks it (`- [x]`) and updates `Next:`. If the session has to stop mid-step, commit the work in progress (a WIP commit, never a stash), say in `Next:` what is half done, and push the branch.
- Pure logic gets native tests, in the same step as the code.
- New components get a README that states their interface and rules. Affected READMEs, Kconfig docs and `docs/` change in the same PR, and new pure sources join the native test build.
- Definitions: edit `protocol/defs/` (or the `hwcaps` YAML) and run the generator. Never hand-edit generated files.
- Third-party sources go into `vendor/` untouched, with a `vendor/MANIFEST` entry and a notices entry.
- If this phase changes something a later phase's scope assumes, edit that later scope in `roadmap.md`, and in `design.md` if the design changed, in this PR. The same goes for the aux and HIL plans when their assumptions change. Deferred work moves into a named later phase, never only into a note.
- If the design turns out wrong or incomplete, stop and ask. The agreed change goes into `design.md` and `decisions.md` in this PR and gets a status note.

## 4. Check

1. CI is the gate; local checks are for iterating (`roadmap.md`, Validation and CI, and the phase's Gate):
   - While building, run the rows of the [checks before a PR](../../../docs/development.md#checks-before-a-pr) table for the areas the PR touches with `python tools/validate.py --only ...`, at zero warnings. Run `quick` before pushing.
   - A PR that adds or changes a check or a toolchain runs that check once locally on Windows. No local `full`.
   - Label the PR `ci:full` when the phase's gate says so, which runs every CI job on both architectures.

   Read `build/validate/summary.json` for local results. Fix failures, and never claim a check passed without its result. On PRs, CI runs only the jobs `--affected` picks (every job with `ci:full`); every job that runs must pass. Name in the PR what ran locally, what is left to CI, and whether it carries `ci:full`.
2. Bench work:
   - Follow `docs/bench.md`, and ask before driving outputs (on the H723, until M10's qualification is merged). Restore the configuration afterwards.
   - If a required check is blocked, report the blocker.
   - Record deferred checks and their pass criteria in `plans/hardware-checklist.md`, with the named later phase.
   - Log actual runs in `plans/hardware-log.md`, and keep the board state current.
   - Without a SWD probe, H723 bring-up uses DFU recovery, the LED code and the crash record. The `debugprobe` escalation (D-39) needs the user's go-ahead.

## 5. Record and finish

1. Update `plans/multi_controller/status.md`:
   - this phase `in review`, and an earlier one `merged` if it was found merged in step 1;
   - its **handoff note** under Handoffs: what later phases can now use (with links to the READMEs that define it), known limits, and deviations from the design;
   - notes for later phases: measurements, findings, anything the next phase must know, and which later scopes this PR edited. Keep it short.
2. Update `phase-<id>.md` with any deviation from the agreed plan. Every step is ticked, and `Next:` says the phase is done.
3. Commit with messages that say what changed and why, and push the branch. Open the PR with `gh pr create --base main`, or `--base multi_controller-v13` for M4a–M4c. The body holds:
   - a summary and the plan link;
   - what ran locally (from `build/validate/summary.txt`) and what is left to CI;
   - bench results or deferred checks;
   - the attribution line the session asks for.

   Put the PR link in the status row and push that too.
4. Tell the user what was built, the PR link, what to review and what is open. Then stop: the next phase starts when the user runs `/multi-phase` again or says go.
