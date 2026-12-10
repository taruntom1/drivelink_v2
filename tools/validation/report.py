"""Console output formatting, JSON/text reports, and GitHub Step Summary."""
import os
from pathlib import Path
import threading

from . import config, state

_REPORT_LOCK = threading.Lock()
_CONSOLE_LOCK = threading.Lock()


def _console_print(*lines, lock=None):
    with (lock or _CONSOLE_LOCK):
        for line in lines:
            print(line, flush=True)


def _format_check_line(check_name, result, record, seconds):
    ccache_note = ' (ccache: off)' if record['ccache'] == 'off' else ''
    line = f'  {check_name:<11} {result}{ccache_note}' + (f'   [{seconds}]' if seconds else '')
    if result.startswith('FAIL'):
        line += f'\n              log: build/validate/{check_name}.log'
    return line


def _print_check_outcome(line, detail, *, lock=None):
    lines = [line]
    if detail:
        lines.extend('      | ' + text for text in detail.splitlines())
    _console_print(*lines, lock=lock)


def format_reused_note(execution, current_worktree):
    """Describe the originating worktree and revision when a pass comes from another worktree."""
    if not isinstance(execution, dict):
        return ''
    source = execution.get('source')
    if not isinstance(source, dict):
        return ''
    origin = source.get('worktree')
    if not isinstance(origin, str) or not origin or origin == current_worktree:
        return ''
    rev = source.get('revision')
    short_rev = rev[:7] if isinstance(rev, str) and rev else 'unknown'
    dirty = '+dirty' if source.get('dirty') else ''
    label = Path(origin).name or origin
    return f'from {label} @ {short_rev}{dirty}'


def write_report(report):
    """Publish only complete reports, preserving the last one if writing fails."""
    with _REPORT_LOCK:
        state._write_json_atomic(config.OUT / 'summary.json', report, prefix='summary-')


def write_summary_text(lines):
    with _REPORT_LOCK:
        state._write_text_atomic(config.OUT / 'summary.txt', '\n'.join(lines) + '\n', prefix='summary-txt-')


def format_duration(seconds):
    if seconds is None:
        return '-'
    if seconds < 60:
        return f'{seconds:.1f} s'
    minutes, rem = divmod(int(round(seconds)), 60)
    return f'{seconds:.1f} s ({minutes}m {rem:02d}s)'


def format_github_summary(report):
    """Render selected checks and their step timings as a Markdown table."""
    req = report.get('request') or {}
    title = ' '.join(req['only']) if req.get('only') else req.get('mode', 'quick')
    verdict = 'PASS' if report.get('status') == 'passed' else 'FAIL'
    lines = [
        f'### Validation timings (`{title}`) — {verdict}',
        '',
        '| Check | Step | Status | Duration |',
        '|---|---|---|---:|',
    ]
    for record in report.get('checks', []):
        if record.get('status') == 'not_selected':
            continue
        status = f"{record['status']} (retried)" if record.get('compiler_crash_retried') else record['status']
        steps = record.get('steps') or []
        lines.append(
            f"| **{record['name']}** | {'*(total)*' if steps else '-'} | {status} "
            f"| {format_duration(record.get('duration_seconds'))} |"
        )
        for i, step in enumerate(steps):
            step_title = step['title'].replace('\n', ' ').replace('|', '\\|')
            step_status = 'failed' if record['status'] == 'failed' and i == len(steps) - 1 else ''
            lines.append(
                f"| | {step_title} | {step_status} | {format_duration(step.get('duration_seconds'))} |"
            )
    return '\n'.join(lines) + '\n\n'


def write_github_summary(report, path=None):
    target = path or os.environ.get('GITHUB_STEP_SUMMARY')
    if not target:
        return
    with open(target, 'a', encoding='utf-8') as stream:
        stream.write(format_github_summary(report))
