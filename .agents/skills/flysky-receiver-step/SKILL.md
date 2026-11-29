---
name: flysky-receiver-step
description: Draft a phase plan for the DriveLink FS-iA10B i-BUS receiver, get the user's approval, then implement the phase and open its pull request. Use for a named or next phase, or for the final pull request after all phases merge.
---

# Implement a FlySky receiver phase

Use this skill in a checkout of `taruntom1/drivelink_v2`. Run one phase per
invocation. Accept a phase number from 1 to 5, or `final` for the integration
PR. With no argument, take the first phase whose PR has yet to merge. If
every phase has merged, check whether the integration PR is ready to open.

## Find the phase

1. Fetch `origin` and locate `origin/codex/flysky-receiver`. Read
   `plans/flysky_receiver/requirements.md` and
   `plans/flysky_receiver/implementation-plan.md` from that branch.
   Read the current repository rules and scoped files before making changes.
2. Check GitHub for the phase PRs. Phase N uses head
   `codex/flysky-receiver-phase-N` and base `codex/flysky-receiver`.
   Confirm the prerequisite PRs merged into that base. A draft, open, or
   closed unmerged PR does not satisfy a dependency. In particular, the
   virtual-device smoke check gates the panel. Physical verification is
   required for final sign-off.
3. Branch from the latest `origin/codex/flysky-receiver` for a new phase.
   Reuse the existing phase branch and PR when resuming. If this checkout
   contains unrelated work, use an isolated worktree. Preserve existing changes
   and branch history.

## Write the phase plan and get approval

- Read the relevant code and scope rules for this phase. Save a plan at
  `plans/flysky_receiver/phase-N-plan.md` on the phase branch. Include the
  approach, affected areas, open decisions, validation, and completion checks.
- Present the plan with its link and ask the user to approve it. If they
  request changes, revise it and ask again. Treat the skill invocation and
  approval of the overall plan as authorization to plan the phase.
- Begin implementation, bench changes, and PR work only after the user
  explicitly approves that phase plan. Record the approval in the phase plan
  before implementing. On resume, reuse the same approved plan. Ask for
  approval again if the scope changes materially or prior approval cannot be
  verified.

## Implement and open the phase PR

- Follow that phase's deliverables and completion check. Run the validation
  required by the active repository rules and the implementation plan.
  Resolve failures caused by the phase before opening a review-ready PR.
  Follow the bench rules and record any deferred hardware checks with their
  pass criteria. If hardware blocks phase 5, report the remaining checks and
  keep final sign-off pending.
- Commit the phase and approved plan on their phase branch and push to
  origin. Open or update
  the PR against `codex/flysky-receiver`. Include the scope, validation
  results, and any deferred bench checks. Confirm the PR base, head, and URL.
  For an open phase PR, check review feedback and CI. Address actionable
  failures or requested changes in scope. If no phase work remains, return
  its link and status. Leave PR merges to the user unless asked to merge.
- Report the PR link, validation, and anything still pending. The next
  invocation picks up after the phase PR merges.

## Open the final PR

After all five phase PRs have merged, look for the final PR. If it was
merged, report that result. Otherwise verify the physical receiver sign-off
and run the full validation gate on the integration branch at the head you
will submit. Fetch and compare with current `origin/main`. Resolve any
integration conflicts on `codex/flysky-receiver` and revalidate if the
submitted head changes. Open or update the PR with base `main` and head
`codex/flysky-receiver`. Include the phase PR links, bench results, and
validation. Confirm the final PR URL and leave it open for review.
