#!/usr/bin/env python3
"""Run DriveLink's validation checks: one list, used locally and by CI.

    python tools/validate.py quick          # generator, native and aux native tests, this OS's host tests (+ agent on Linux)
    python tools/validate.py full           # every check below (docs/development.md says when)
    python tools/validate.py --only fw-nolog
    python tools/validate.py --list
    python tools/validate.py --affected origin/main   # CI job and matrix filter for PRs

Standard library only. Implementation lives in tools/validation/;
the guide is in docs/development.md ("Validation").
"""
import sys

from validation.cli import main

if __name__ == '__main__':
    sys.exit(main())
