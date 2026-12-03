---
name: aux-phase
description: Run the next implementation phase of the DriveLink auxiliary controller (plans/aux_controller/) from where the last session stopped, in the drivelink_v2 repo. Use when the user says to continue, resume or start the next aux controller phase or sub-phase, names one (phase 3, 3b ...), or invokes /aux-phase with no other prompt. Optional argument is the phase or sub-phase id; without one, take the next phase in plans/aux_controller/status.md.
---

# Run an aux controller phase

The skill lives at `.claude/skills/aux-phase/SKILL.md` in this repo. Read that
file now and follow it as written; it is the only copy to edit. This stub
exists because a symlink checks out as a plain text file on Windows, where
`core.symlinks` is off.
