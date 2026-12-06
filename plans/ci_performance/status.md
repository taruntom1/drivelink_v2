# Build, validation and CI performance — Status

[Design](design.md) · [Implementation plan](implementation.md).

- **Branches.** The integration branch is `ci-performance`. Each phase is a PR
  from `ci-performance-phase-<N>` into it.
- **Promotion.** The promote PR merges `ci-performance` into `main`.

States: planned, in progress, in review, merged. A phase split into
sub-phases has one row per sub-phase (`4a`, `4b`, …) in place of its own.

| Phase | Scope | State | PR |
|---|---|---|---|
| 0 | Baseline, timings and timeouts | merged | [#180](https://github.com/taruntom1/drivelink_v2/pull/180) |
| 1 | Builds that stay incremental | in progress | |
| 2 | ccache everywhere, locally | planned | |
| 3 | CI job selection (path filter, amd64 on PRs, no `fw` job) | planned | |
| 4 | Compiler and FetchContent caches in CI | planned | |
| 5 | Prebuilt CI images | planned | |
| 6 | Passes shared across worktrees | planned | |
| 7 | Three concurrency levels | planned | |
| Promote | `ci-performance` → `main` | planned | |

## Baseline

Measured on 2026-12-06, before any phase. The detail is in
[design §1.1](design.md#11-what-was-measured).

| Measure | Value |
|---|---|
| PR CI wall clock (full run on `main`) | 15–18 min |
| CI job-minutes per full run | 80 (29 jobs) |
| Host Windows tests job | 14.6–18.4 min (`host-win` 1027 s; ~13 min compile) |
| Setup and container pulls per run | ~18 job-min |
| Local `host-win`, warm | 6.5–7.7 min (~85 objects recompile per commit) |
| Local `gen` | 40–58 s |
| New worktree `host-win` build | 345 objects, cold (no Windows or WSL ccache) |

## Handoffs

There is one short note per finished phase or sub-phase. It records:
- what later phases can now use, with links;
- the measured effect against the baseline;
- known limits;
- deviations from the design.

See Continuity in the [implementation plan](implementation.md#continuity).

### Phase 0 — Baseline, timings and timeouts ([#180](https://github.com/taruntom1/drivelink_v2/pull/180))

- **Available to later phases:**
  - `build/validate/summary.json` now records additive `steps: [{title, duration_seconds}]` per executed check ([JSON report](../../docs/development.md#json-report-schema-version-1)).
  - Under GitHub Actions, `tools/validate.py` appends a per-check and per-step Markdown timing table to `$GITHUB_STEP_SUMMARY` ([CI docs](../../docs/development.md#ci-githubworkflowsciyml-and-githubworkflowsdocsyml)).
  - `ci-performance` is a temporary push trigger in `.github/workflows/ci.yml` so merged phase PRs run the full CI suite and produce step summaries before promotion.
  - All 17 CI jobs have job-level `timeout-minutes` (~3× measured max, 10-minute floor; Windows test/package steps keep 45/30-minute step timeouts inside 55/35-minute job timeouts).
- **Measured effect:**
  - Recorded baseline CI durations across runs `47561664435`, `47551139364`, `47522290110` (`host-windows-tests` 659–1092 s, `host-linux-tests` 557–628 s, `host-windows-package` 280–443 s, `ros` 212–316 s) and Phase 0 local cold-worktree timings across 16 of 17 `validate.py` checks (`host-win` 793.8 s with 473.1 s build and 246.4 s ctest+integration, `host-linux` 396.0 s, `ros-jazzy` 306.7 s, `ros-deb` 296.2 s, `ros` 237.8 s).
- **Known limits:**
  - `steps` is `null` for checks that did not execute in the current invocation (`reused`, `unavailable`, `not_selected`, `skipped_after_failure`).
  - Step `kind` (`build` / `test`) is deferred to Phase 7.
  - The `ci-performance` push trigger (in `.github/workflows/ci.yml`, `CLAUDE.md`, `docs/development.md`) is temporary and must be removed in the promote PR.
  - Locally on this Windows PC, `guide` was skipped because `node`/`npm` are not installed (`guide-preview` runs in CI).
- **Deviations from the design:** none.
