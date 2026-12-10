"""DriveLink validation package (stdlib only).

Submodules (acyclic DAG):
  config       paths, constants, exceptions, dataclasses, lightweight helpers
  toolchains   toolchain discovery, environment setup, and cache wiring
  plans        step planners for each validation check
  checks       check registry, input pathspecs, and check selection
  state        git queries, fingerprinting, file locking, shared/worktree state
  ci_affected  CI job graph, architecture matrices, and --affected selection
  ci_images    prebuilt GHCR CI image tagging and manifest inspection
  report       console output formatting, JSON/text reports, GitHub summary
  runner       subprocess execution, retry, warning scan, ccache status
  scheduler    work-plan resolution, serial runner, concurrent scheduler
  cli          CLI argument parsing and top-level orchestration
"""
