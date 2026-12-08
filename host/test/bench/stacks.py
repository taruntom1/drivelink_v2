"""Parse minimum free stack bytes across firmware high-water marks."""
import re


STACK_MIN = 1024
STACK_MARK = re.compile(r'Stack high-water:[ \t]+(\S+)[ \t]+(\d+) bytes free\b')


def parse(text):
    stacks = {}
    for name, free in STACK_MARK.findall(text):
        free = int(free)
        stacks[name] = min(stacks.get(name, free), free)
    return stacks


def require_free(stacks, names, min_free=STACK_MIN):
    """Require each named task to have more than min_free bytes free."""
    names = set(names)
    missing = sorted(names - stacks.keys())
    low = {name: stacks[name] for name in sorted(names & stacks.keys()) if stacks[name] <= min_free}
    if missing or low:
        raise AssertionError(('stack high-water gate', 'missing', missing, 'low', low))


def require_baseline(stacks, baseline):
    require_free(stacks, stacks.keys() | baseline.keys())
    regressed = {name: {'free': stacks[name], 'baseline': expected}
                 for name, expected in baseline.items() if expected - stacks[name] > 256}
    if regressed:
        raise AssertionError(('stack regression >256 bytes', regressed))
