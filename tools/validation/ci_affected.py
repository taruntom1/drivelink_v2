"""CI job graph, architecture matrices, and --affected selection."""
import json
import subprocess
import sys

from . import checks, config, state

# CI jobs of .github/workflows/ci.yml (tag-only jobs aside): the checks each
# runs and the jobs it needs. `--affected` turns changed files into these
# jobs' run flags and architecture matrices.
CI_JOBS = {
    'host-windows-tests': config.CiJob(('host-win',)),
    'host-windows-package': config.CiJob(('installer',)),
    'host-linux-tests': config.CiJob(('host-linux',)),
    'agent': config.CiJob(('agent',)),
    'ros': config.CiJob(('ros',)),
    'linux-package': config.CiJob(('deb',)),
    'linux-install': config.CiJob(('deb',), needs=('linux-package',),  # installs the job's .deb
                                   inputs=('host/test/installed_packages_smoke.py',
                                           'host/test/installed_gui_smoke.py')),
    'ros-deb': config.CiJob(('ros-deb',)),
    'apt-repo': config.CiJob(('apt-repo',), needs=('linux-package', 'ros-deb')),
    'apt-install': config.CiJob(('ros-deb-install',), needs=('apt-repo',)),
    'firmware': config.CiJob(('fw-nolog', 'fw-s3-hil-app')),
    'aux-s3': config.CiJob(('aux-s3',)),
    'firmware-package': config.CiJob(('fw-s3-package',)),
    'fw-h723': config.CiJob(('fw-h723',)),
    'guide-preview': config.CiJob(('guide',), needs=('host-linux-tests', 'firmware-package', 'apt-repo'),
                                   inputs=('tools/apt_repo.py', 'tools/package_fw.py')),
    'hil-unit': config.CiJob(('hil-unit',)),
    'native-tests': config.CiJob(('gen', 'native', 'aux-native')),
}

# Architecture matrices in .github/workflows/ci.yml. PRs run amd64; pushes,
# tags, workflow_dispatch, and PRs labelled ci:full (every job) run every cell.
CI_ARCHES = ('amd64', 'arm64')
PR_ARCHES = ('amd64',)
CI_MATRICES = {
    'linux-package': (
        {'release': '26.04', 'arch': 'amd64', 'runner': 'ubuntu-latest', 'profile': 'host', 'image_key': 'image-host'},
        {'release': '26.04', 'arch': 'arm64', 'runner': 'ubuntu-24.04-arm', 'profile': 'host', 'image_key': 'image-host'},
        {'release': '24.04', 'arch': 'amd64', 'runner': 'ubuntu-latest', 'profile': 'agent', 'image_key': 'image-agent-2404'},
        {'release': '24.04', 'arch': 'arm64', 'runner': 'ubuntu-24.04-arm', 'profile': 'agent', 'image_key': 'image-agent-2404'},
    ),
    'linux-install': (
        {'release': '26.04', 'arch': 'amd64', 'runner': 'ubuntu-latest'},
        {'release': '26.04', 'arch': 'arm64', 'runner': 'ubuntu-24.04-arm'},
        {'release': '24.04', 'arch': 'amd64', 'runner': 'ubuntu-latest'},
        {'release': '24.04', 'arch': 'arm64', 'runner': 'ubuntu-24.04-arm'},
    ),
    'ros-deb': (
        {'distro': 'lyrical', 'arch': 'amd64', 'runner': 'ubuntu-latest'},
        {'distro': 'lyrical', 'arch': 'arm64', 'runner': 'ubuntu-24.04-arm'},
        {'distro': 'jazzy', 'arch': 'amd64', 'runner': 'ubuntu-latest'},
        {'distro': 'jazzy', 'arch': 'arm64', 'runner': 'ubuntu-24.04-arm'},
    ),
    'apt-install': (
        {'release': '26.04', 'distro': 'lyrical', 'arch': 'amd64', 'runner': 'ubuntu-latest'},
        {'release': '26.04', 'distro': 'lyrical', 'arch': 'arm64', 'runner': 'ubuntu-24.04-arm'},
        {'release': '24.04', 'distro': 'jazzy', 'arch': 'amd64', 'runner': 'ubuntu-latest'},
        {'release': '24.04', 'distro': 'jazzy', 'arch': 'arm64', 'runner': 'ubuntu-24.04-arm'},
    ),
}

# A change here selects every check: the commands or the jobs themselves moved.
SELECTS_ALL = ['.github', 'tools/validate.py', 'tools/validation', 'tools/ci.Dockerfile']


def affected(rev):
    """(check names, job names, reason): the checks the commits since the merge
    base with `rev` touch, and the CI jobs whose own `inputs` they touch. No
    revision, a change in SELECTS_ALL, or a git error selects every check
    (fail open)."""
    everything = [c.name for c in checks.CHECKS]
    if rev is None:
        return everything, [], 'no base revision: every check'

    def changed(*spec):
        return state.git('diff', '--name-only', f'{rev}...HEAD', '--', *spec).strip()
    try:
        if changed(*SELECTS_ALL):
            return everything, [], f"{' or '.join(SELECTS_ALL)} changed: every check"
        selected_checks = [c.name for c in checks.CHECKS if changed(*checks.check_pathspec(c))]
        jobs = [job for job, spec in CI_JOBS.items() if spec.inputs and changed(*spec.inputs)]
        return selected_checks, jobs, f'changes since {rev}'
    except (OSError, subprocess.CalledProcessError) as error:
        detail = getattr(error, 'stderr', b'') or b''
        detail = detail.decode('utf-8', 'replace').strip() or str(error)
        return everything, [], f'git diff failed ({detail}): every check'


def ci_jobs(selected_checks, jobs=()):
    """{job: run} for CI_JOBS: a job runs when one of its checks is selected,
    it is in `jobs` (its own inputs changed), or a running job needs it."""
    run = {job for job, spec in CI_JOBS.items() if set(spec.checks) & set(selected_checks)} | set(jobs)
    pending = list(run)
    while pending:
        for need in CI_JOBS[pending.pop()].needs:
            if need not in run:
                run.add(need)
                pending.append(need)
    return {job: job in run for job in CI_JOBS}


def ci_matrices(arches=CI_ARCHES):
    """{job: {'include': [cell, ...]}} for the matrix jobs filtered by `arches`."""
    wanted = set(arches)
    return {
        job: {'include': [dict(cell) for cell in cells if cell['arch'] in wanted]}
        for job, cells in CI_MATRICES.items()
    }


def print_affected(rev, full=False):
    """Print the selection for CI. `full` (the ci:full PR label) selects every
    check and job on every architecture, whatever the commits touch."""
    if full:
        selected_checks, own, reason = [c.name for c in checks.CHECKS], [], 'ci:full: every check'
    else:
        selected_checks, own, reason = affected(rev)
    jobs = ci_jobs(selected_checks, own)
    arches = list(CI_ARCHES if (rev is None or full or reason.startswith('git diff failed')) else PR_ARCHES)
    matrices = ci_matrices(arches)
    if reason.startswith('git diff failed') and config.GROUPS:
        print(f'::warning::validate.py --affected: {reason}', file=sys.stderr, flush=True)
    print(f"Affected checks ({reason}): {', '.join(selected_checks) or 'none'}", file=sys.stderr)
    print(f"CI jobs to run: {', '.join(job for job, on in jobs.items() if on) or 'none'}", file=sys.stderr)
    print(f"CI architectures: {', '.join(arches)}", file=sys.stderr)
    print(json.dumps({'checks': selected_checks, 'jobs': jobs, 'arches': arches, 'matrices': matrices},
                     separators=(',', ':')), flush=True)
    return 0
