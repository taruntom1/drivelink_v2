---
name: multi-phase
description: Run the next phase of DriveLink's multi-controller support (plans/multi_controller/, main-controller firmware on more MCUs, starting with the STM32H723) from where the last session stopped, in the drivelink_v2 repo. Use when the user says to continue, resume or start the next multi-controller phase or sub-phase, names one (M2, M4b ...), or invokes /multi-phase with no other prompt. Optional argument is the phase or sub-phase id; without one, take the next phase in plans/multi_controller/status.md.
---

# Run a multi-controller phase

The skill lives at `.claude/skills/multi-phase/SKILL.md` in this repo. Read
that file now and follow it as written; it is the only copy to edit. This
stub exists because a symlink checks out as a plain text file on Windows,
where `core.symlinks` is off.
