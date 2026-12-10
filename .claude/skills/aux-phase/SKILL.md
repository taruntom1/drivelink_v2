---
name: aux-phase
description: Run the next implementation phase of the DriveLink auxiliary controller (plans/aux_controller/) from where the last session stopped, in the drivelink_v2 repo. Use when the user says to continue, resume or start the next aux controller phase or sub-phase, names one (phase 3, 3b ...), or invokes /aux-phase with no other prompt. Optional argument is the phase or sub-phase id; without one, take the next phase in plans/aux_controller/status.md.
---

# Run an aux controller phase

This file lives in the repo at `.claude/skills/aux-phase/SKILL.md` (Claude Code). `.agents/skills/aux-phase/SKILL.md` is a stub that sends Codex and Antigravity here; edit only this file (and the stub's frontmatter if the name or description changes).

The work is planned in `plans/aux_controller/`: `design.md` (what), `implementation.md` (the phases, their scope and the workflow) and `status.md` (progress and notes for later phases). One session runs one phase or sub-phase. Every phase is planned with the user before any code, ends in a PR into `main`, and then stops. (Phases 0–8 went into the `aux_controller` feature branch, which was promoted into `main` and retired on 2026-12-10.) Follow these stages in order and don't skip the approval points.

## Hard rules

- PRs go into `main`. Never merge a PR, and never push to `main` directly (plan and status changes travel in the phase PR).
- Decisions are the user's. Ask with options and a recommendation (the agent's question tool where it has one, such as AskUserQuestion in Claude Code, otherwise in chat; recommended option first, at most 4 questions per round, each question standing on its own). Record every answer in the phase's section of `implementation.md`.
- Ask before changing the wire protocol or a safety rule, and before driving output pins on a board (root `CLAUDE.md`).
- Read each `CLAUDE.md` along the path of every file before editing it, and follow the repo rules over this skill where they differ.
- Nothing in the repo may be named `aux` (with or without an extension): Windows reserves it.
- Git in worktrees: never bare `git stash`; set work aside with a WIP commit.
- After the PR is open, stop. The next phase starts only when the user says so.

## 1. Orient

1. Git:
   - `git fetch origin`.
   - If the session sits on a branch with unrelated uncommitted work, stop and tell the user.
2. Read `plans/aux_controller/status.md` in full on `origin/main` (`git show origin/main:plans/aux_controller/status.md`), then the workflow in `implementation.md`.
3. Pick the work:
   - the argument, if one was given (`3`, `3b`);
   - otherwise the first phase or sub-phase that is not `merged`.
   - If an earlier one is `in review`, check its PR with `gh pr view <n> --json state,mergedAt`. Merged: it is marked `merged` in this phase's status update. Still open: if the picked one needs its code, stop and tell the user it must wait for that merge (never stack on an open branch); if it doesn't, it may start from `main` as it is.
   - If the picked one is `in progress` and its branch exists on origin, resume it: read its section in `implementation.md` (its step checklist and `Next:` line) and check them against the branch's commits, then tell the user where it stands and continue from `Next:`.
4. Branch (no sync step: phases branch from `main`):
   - If `aux_controller-phase-<id>` exists on origin, switch to it and pull.
   - Otherwise create it from `origin/main` and say so.
5. Read for the phase:
   - its section in `implementation.md`, the Continuity and the Validation and CI sections, and every status note addressed to it or to "later phases";
   - the handoff notes in `status.md` of the phases it builds on, and the component READMEs they link;
   - the sections of `design.md` it implements;
   - the code, docs and `CLAUDE.md` files of the areas its scope names, enough to plan concretely (file paths, existing tests, generator, validation checks in `docs/development.md`);
   - `plans/hardware-checklist.md` for a bench phase.

## 2. Plan with the user (approval point)

1. Ask the open questions for this phase in rounds, each with 2 to 4 options and a recommendation first. Cover what the scope and design leave open: structure and file layout, interfaces, test approach, the validation gate, bench steps, and anything earlier status notes flagged. Show what the code tells you in the question itself.
2. **Size it.** Estimate the changed lines (code, tests and docs; generated outputs not counted). If it is more than about 4000, propose a split into sub-phases `<N>a`, `<N>b`, … with a scope, gate and exit criteria each, and ask the user. Each sub-phase gets its own branch (`aux_controller-phase-<N><x>`), PR and status row; the first one's PR carries the phase plan. If the user agrees and the current branch was named for the whole phase, rename it to the first sub-phase's name.
3. Post a short plan summary: files, steps, tests, the validation gate, exit criteria, the size estimate. Start building only after the user agrees.
4. Record the agreed plan in the phase's section of `implementation.md` (replace the scope-only text with scope plus the detailed plan): the steps as a checklist (`- [ ]`) with their tests, and a `Next:` line at the top of the section naming the first step. Add sub-phase rows to `status.md` if split, set the state to `in progress`, and commit that on the phase branch.

## 3. Build

- Keep the task list current. Implement in the order the plan gives, committing in coherent steps.
- The commit that finishes a plan step also ticks it (`- [x]`) in the phase's section and updates the `Next:` line. If the session has to stop mid-step, commit the work in progress (a WIP commit, never a stash), say in `Next:` what is half done, and push the branch.
- Pure logic gets native tests, with the tests in the same step as the code; the transport conformance suite grows with the code it covers. New components get a README that states their interface and rules; affected READMEs, Kconfig docs and `docs/` change in the same PR. New pure sources join the native test build.
- If this phase changes something a later phase's scope assumes, edit that later scope in `implementation.md` (and `design.md` if the design changed) in this PR. Deferred work moves into a named later phase, never only into a note.
- Definitions: edit `protocol/defs/` and run `python tools/gen/gen.py`; never hand-edit generated files.
- If the design turns out wrong or incomplete, stop and ask; the agreed change goes into `design.md` in this PR and gets a status note.

## 4. Check

1. CI is the gate; local checks are for iterating ([checks before a PR](../../../docs/development.md#checks-before-a-pr)).
   - While building, run the rows of that table for the areas the PR touches (the aux rows included) with `python tools/validate.py --only ...`, at zero warnings. Run `quick` before pushing.
   - A PR that adds or changes a check or a toolchain runs that check once locally on Windows, and gets the `ci:full` label so CI runs every job on both architectures. No local `full` is needed.
   - Read `build/validate/summary.json` for local results, and never claim a check passed without its result.
   - On PRs, CI runs only the jobs `--affected` picks (every job with `ci:full`); every job that runs must pass. Name in the PR what ran locally, what is left to CI, and whether it carries `ci:full`.
2. Bench work: follow `docs/bench.md`, ask before driving outputs, restore the configuration. Phases 2, 8, 9 and 11 require their bench checks before the PR. Phase 7 requires its two-devkit gate, and Phase 12 requires its third-board fixture gate. If a required check is blocked, report the blocker. Record deferred checks and their pass criteria in `plans/hardware-checklist.md`, with the named later phase or equipment-dependent follow-up. Log actual runs in `plans/hardware-log.md`.

## 5. Record and finish

1. Update `plans/aux_controller/status.md`: this phase `in review` (and the earlier phase `merged` if found merged in step 1); its **handoff note** under Handoffs (what later phases can now use, with links to the component READMEs that define it, known limits, deviations from the design); and notes for later phases: measurements, findings, anything the next phase must know, and which later scopes this PR edited. Keep it short.
2. Update this phase's section in `implementation.md` with any deviation from the agreed plan; every step is ticked and `Next:` says the phase is done.
3. Commit with messages that say what changed and why, push the branch, and open a PR into `main` with `gh pr create --base main`. The body: a summary, the plan section link, what ran locally (from `build/validate/summary.txt`) and what is left to CI, bench results or deferred checks, and the attribution line the session asks for. Put the PR link in the status row and push that too.
4. Tell the user what was built, the PR link, what to review, and what is open. Then stop: the next phase starts when the user runs `/aux-phase` again or says go.
