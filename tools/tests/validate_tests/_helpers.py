"""Shared helpers for tools/tests/validate_tests/."""
import io
import json
from pathlib import Path
import sys
import tempfile
from unittest import mock

TOOLS_DIR = Path(__file__).resolve().parents[2]
TESTS_DIR = Path(__file__).resolve().parents[1]
for _path in (str(TESTS_DIR), str(TOOLS_DIR)):
    if _path not in sys.path:
        sys.path.insert(0, _path)

from validation import checks, cli, config, runner, state  # noqa: E402

REAL_RUN_CHECK = runner.run_check
REAL_RUN_STEP = runner.run_step


class Output(io.StringIO):
    def reconfigure(self, **kwargs):
        pass


def parse_yaml_subset(text):
    """Parse indentation-based YAML mappings, lists of mappings, and block scalars."""
    root = {}
    stack = [(-1, root, None, None)]
    block = None

    def unquote(val):
        if len(val) >= 2 and val[0] == val[-1] and val[0] in ("'", '"'):
            return val[1:-1]
        return val

    for raw in text.splitlines():
        if block is not None:
            stripped = raw.strip()
            indent = len(raw) - len(raw.lstrip(' '))
            if stripped and indent <= block[0]:
                block[1][block[2]] = '\n'.join(block[3])
                block = None
            else:
                block[3].append(raw)
                continue

        stripped = raw.strip()
        if not stripped or stripped.startswith('#'):
            continue
        indent = len(raw) - len(raw.lstrip(' '))
        while len(stack) > 1 and stack[-1][0] >= indent:
            stack.pop()
        parent = stack[-1][1]

        if stripped.startswith('- '):
            if isinstance(parent, dict) and not parent and stack[-1][2] is not None:
                new_list = []
                stack[-1][2][stack[-1][3]] = new_list
                stack[-1] = (stack[-1][0], new_list, stack[-1][2], stack[-1][3])
                parent = new_list
            rest = stripped[2:].strip()
            if rest.startswith('{') or ':' not in rest:
                if isinstance(parent, list):
                    parent.append(rest)
                continue
            item = {}
            if isinstance(parent, list):
                parent.append(item)
            key, _, val = rest.partition(':')
            key, val = key.strip(), val.strip()
            if val in ('|', '|-', '>', '>-'):
                item[key] = ''
                block = (indent, item, key, [])
            elif val == '':
                child = {}
                item[key] = child
                stack.append((indent + 1, item, None, None))
                stack.append((indent + 2, child, item, key))
            else:
                item[key] = unquote(val)
                stack.append((indent + 1, item, None, None))
            continue

        if ':' in stripped and isinstance(parent, dict):
            key, _, val = stripped.partition(':')
            key, val = key.strip(), val.strip()
            if val in ('|', '|-', '>', '>-'):
                parent[key] = ''
                block = (indent, parent, key, [])
            elif val == '':
                child = {}
                parent[key] = child
                stack.append((indent, child, parent, key))
            else:
                parent[key] = unquote(val)

    if block is not None:
        block[1][block[2]] = '\n'.join(block[3])
    return root


class SchedulerHarnessMixin:
    """Shared scratch workspace and fake-step runner for scheduler test suites."""

    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.root = Path(folder.name)
        self.out = self.root / 'build' / 'validate'
        self.shared_passes = self.root / 'shared' / 'passes.json'
        self.source = {'revision': 'c' * 40, 'dirty': False, 'worktree': str(self.root)}

    def py_step(self, title, code='pass', *, kind='test'):
        return config.Step(title, [sys.executable, '-c', code], cwd=self.root, kind=kind)

    def run_scheduler(self, fake_checks, args, *, step_hook=None, ci=False, fingerprint_fn=None):
        stdout = Output()

        def tracked_run_step(name, step, log, verbose, *, line_prefix=None, console_lock=None):
            if step_hook is not None:
                step_hook(name, step)
            return REAL_RUN_STEP(name, step, log, verbose, line_prefix=line_prefix, console_lock=console_lock)

        fp = fingerprint_fn or (lambda check: f'fp-{check.name}')
        with mock.patch.object(config, 'ROOT', self.root), \
                mock.patch.object(config, 'OUT', self.out), \
                mock.patch.object(config, 'WINDOWS', False), \
                mock.patch.object(config, 'GROUPS', False), \
                mock.patch.object(config, 'CI', ci), \
                mock.patch.object(checks, 'CHECKS', fake_checks), \
                mock.patch.object(state, 'revision', return_value='ccccccc'), \
                mock.patch.object(state, 'source_snapshot', return_value=dict(self.source)), \
                mock.patch.object(state, 'shared_passes_path', return_value=self.shared_passes), \
                mock.patch.object(state, 'fingerprint', side_effect=fp), \
                mock.patch.object(runner, 'run_step', side_effect=tracked_run_step), \
                mock.patch('sys.stdout', stdout):
            code = cli.main(list(args))
        report = json.loads((self.out / 'summary.json').read_text(encoding='utf-8'))
        summary_txt = (self.out / 'summary.txt').read_text(encoding='utf-8')
        return code, report, stdout.getvalue(), summary_txt

    @staticmethod
    def assert_no_test_overlaps(test_case, report):
        intervals = []
        for record in report['checks']:
            for step in record.get('steps') or []:
                if step.get('kind') == 'test':
                    intervals.append((record['name'], step['title'], step['started_at'], step['finished_at']))
        intervals.sort(key=lambda item: (item[2], item[3]))
        for i in range(1, len(intervals)):
            prev_name, prev_title, _, prev_end = intervals[i - 1]
            cur_name, cur_title, cur_start, _ = intervals[i]
            test_case.assertGreaterEqual(
                cur_start, prev_end,
                f'test steps overlapped: {prev_name}/{prev_title} ended {prev_end}, '
                f'{cur_name}/{cur_title} started {cur_start}',
            )
