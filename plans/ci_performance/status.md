# Build, validation and CI performance — Status

[Design](design.md) · [Implementation plan](implementation.md).

- **Branches.** The integration branch is `ci-performance`. Each phase is a PR
  from `ci-performance-phase-<N>` into it.
- **Promotion.** The promote PR merges `ci-performance` into `main`.

States: planned, in progress, in review, merged. A phase split into
sub-phases has one row per sub-phase (`4a`, `4b`, …) in place of its own.

| Phase | Scope | State | PR |
|---|---|---|---|
| 0 | Baseline, timings and timeouts | in progress | |
| 1 | Builds that stay incremental | planned | |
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

(None yet.)
