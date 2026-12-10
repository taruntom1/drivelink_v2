"""Subprocess execution, compiler-crash retry, warning scan, and single-check run."""
import contextlib
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import threading
import time

from . import config, report, state

_STEP_RUN_CONTEXT = threading.local()

CCACHE_CHECKS = frozenset({
    'native', 'aux-native', 'host-win', 'installer', 'host-linux', 'agent', 'deb',
    'ros', 'ros-jazzy', 'ros-deb', 'ros-deb-install',
    'fw-s3', 'fw-nolog', 'fw-s3-hil-app', 'aux-s3', 'fw-s3-package',
})
DOCKER_CCACHE_CHECKS = frozenset({'ros-jazzy', 'ros-deb', 'ros-deb-install'})
IDF_CCACHE_CHECKS = frozenset({'fw-s3', 'fw-nolog', 'fw-s3-hil-app', 'aux-s3', 'fw-s3-package'})


def warning_lines(output):
    return [line for line in output.splitlines() if 'warning:' in line]


def execute(program, step, env, log, verbose, *, line_prefix='', console_lock=None):
    lines = []
    # A timed-out/crashed test can leave a descendant holding stdout. A pipe's
    # EOF then never arrives, even after CTest exits. Tail a regular file until
    # the command exits instead. Independent handles keep the writer's offset
    # untouched; O_TEMPORARY lets Windows delete it after the last child closes.
    with tempfile.NamedTemporaryFile() as output:
        reader_fd = os.open(output.name, os.O_RDONLY | getattr(os, 'O_TEMPORARY', 0)
                            | getattr(os, 'O_BINARY', 0))
        with os.fdopen(reader_fd, 'rb') as reader, \
                subprocess.Popen([program, *step.argv[1:]], cwd=step.cwd, env=env,
                                 stdin=subprocess.DEVNULL, stdout=output,
                                 stderr=subprocess.STDOUT) as process:
            pending = b''
            while True:
                exited = process.poll() is not None
                pending += reader.read()
                chunks = pending.split(b'\n')
                pending = chunks.pop()
                if exited and pending:
                    chunks.append(pending)
                for raw in chunks:
                    line = raw.decode('utf-8', 'replace').rstrip('\r')
                    lines.append(line)
                    log.write(line + '\n')
                    if verbose:
                        report._console_print(f'{line_prefix}{line}', lock=console_lock)
                log.flush()
                if exited:
                    break
                time.sleep(0.05)
    log.flush()
    return process.returncode, lines


def run_step(name, step, log, verbose, *, line_prefix=None, console_lock=None):
    """Run one step. Returns True if it passed only after a compiler-crash retry."""
    env = step.env or os.environ
    program = shutil.which(step.argv[0], path=env.get('PATH'))
    if not program:
        raise config.Failed(f'{step.title}: {step.argv[0]} not found')
    prefix = (f'[{name}] ' if verbose and not config.GROUPS else '') if line_prefix is None else line_prefix
    header = f"$ {' '.join(map(str, step.argv))}   (in {step.cwd})"
    log.write(header + '\n')
    if config.GROUPS:
        report._console_print(f'::group::{name}: {step.title}', lock=console_lock)
    if verbose:
        report._console_print(f'{prefix}{header}', lock=console_lock)
    code, lines = execute(program, step, env, log, verbose,
                          line_prefix=prefix, console_lock=console_lock)
    # The Windows xtensa GCC now and then segfaults on an IDF source in a full
    # build (firmware/CLAUDE.md, "Build traps"). The build tool resumes where
    # it stopped, so run the step once more. A crash that is not random fails
    # again, and the retry is named in the result.
    crashed = code != 0 and any('internal compiler error' in line for line in lines)
    if crashed:
        log.write('Compiler crash: running this step once more\n')
        code, again = execute(program, step, env, log, verbose,
                              line_prefix=prefix, console_lock=console_lock)
        lines += again
    if config.GROUPS:
        report._console_print('::endgroup::', lock=console_lock)
    if code != 0:
        raise config.Failed(f'{step.title} failed (exit {code})', '\n'.join(lines[-25:]))
    warnings = warning_lines('\n'.join(lines)) if step.warning_free else []
    if warnings:
        raise config.Failed(f'{step.title} has compiler warnings; the build must stay warning-free',
                            '\n'.join(warnings[:25]), warned=True)
    return crashed


def check_ccache_status(check_name, steps):
    """Return 'on', 'off', or None for a check's executed steps."""
    if check_name not in CCACHE_CHECKS or not steps:
        return None
    if check_name in DOCKER_CCACHE_CHECKS:
        return 'off' if os.environ.get('CCACHE_DISABLE') == '1' else 'on'
    if check_name in IDF_CCACHE_CHECKS:
        env = steps[0].env or os.environ
        if env.get('CCACHE_DISABLE') == '1':
            return 'off'
        if env.get('IDF_CCACHE_ENABLE') == '1' or shutil.which('ccache', path=env.get('PATH')):
            return 'on'
        return 'off'
    for step in steps:
        env = step.env
        if env and env.get('CCACHE_DISABLE') != '1' and (
                env.get('CMAKE_CXX_COMPILER_LAUNCHER') or env.get('CMAKE_C_COMPILER_LAUNCHER')):
            return 'on'
    return 'off'


def run_check(check, steps, previous, verbose, timings=None, *,
              step_gate=None, line_prefix=None, console_lock=None):
    """Run the steps. Returns True if a step needed its compiler-crash retry."""
    if step_gate is None:
        step_gate = getattr(_STEP_RUN_CONTEXT, 'step_gate', None)
    if line_prefix is None:
        line_prefix = getattr(_STEP_RUN_CONTEXT, 'line_prefix', None)
    if console_lock is None:
        console_lock = getattr(_STEP_RUN_CONTEXT, 'console_lock', None)
    with open(config.OUT / f'{check.name}.log', 'w', encoding='utf-8') as log:
        if previous.get('warned') and check.build_dir and check.build_dir.is_dir():
            # Ninja would not recompile the file that warned, and the warning
            # would be gone from the next log. Build it all again instead.
            log.write(f'The last run had warnings: removing {check.build_dir}\n')
            shutil.rmtree(check.build_dir)
        retried = False
        for idx, step in enumerate(steps):
            gate = step_gate(step.kind, first=(idx == 0)) if step_gate is not None else contextlib.nullcontext()
            with gate:
                step_started_at = config.utc_now()
                step_started = time.monotonic()
                try:
                    if run_step(check.name, step, log, verbose,
                                line_prefix=line_prefix, console_lock=console_lock):
                        retried = True
                finally:
                    if timings is not None:
                        timings.append({
                            'title': step.title,
                            'kind': step.kind,
                            'started_at': step_started_at,
                            'finished_at': config.utc_now(),
                            'duration_seconds': round(time.monotonic() - step_started, 3),
                        })
        return retried


def execute_check_item(item, records, report_doc, worktree_state, state_file, passes_file, shared_passes,
                       verbose, concurrency):
    check, steps, covered, _, _, _ = item
    record = records[check.name]
    record['input_fingerprint'] = covered
    record['concurrency'] = concurrency
    detail = ''
    started = time.monotonic()
    exec_source = dict(report_doc['source']) if isinstance(report_doc.get('source'), dict) else {}
    exec_source.setdefault('worktree', str(config.ROOT.resolve()))
    execution = {'source': exec_source, 'started_at': config.utc_now(), 'finished_at': None}
    with state._WORKTREE_STATE_LOCK:
        raw_prev = worktree_state.get(check.name)
        previous = dict(raw_prev) if isinstance(raw_prev, dict) else {}
    state_entry = {
        'warned': False,
        'build_dir': str(check.build_dir) if check.build_dir else None,
    }
    step_timings = []
    retried = False
    try:
        retried = run_check(check, steps, previous, verbose, step_timings)
        result = 'pass (after one retry of a compiler crash)' if retried else 'pass'
        record['status'] = 'passed'
        record['compiler_crash_retried'] = retried
    except config.Failed as failure:
        result, detail = f'FAIL: {failure}', failure.detail
        state_entry['warned'] = bool(failure.warned)
        record['status'] = 'failed'
        record['failure_reason'] = str(failure)
        record['diagnostic_excerpt'] = failure.detail or None
        if config.GROUPS:
            report._console_print(f'::error::{check.name}: {failure}')
    except Exception as error:
        reason = f'internal error: {error}'
        result, detail = f'FAIL: {reason}', ''
        record['status'] = 'failed'
        record['failure_reason'] = reason
        record['diagnostic_excerpt'] = None
        if config.GROUPS:
            report._console_print(f'::error::{check.name}: {reason}')
    elapsed = time.monotonic() - started
    seconds = f'{elapsed:.0f} s'
    execution['finished_at'] = config.utc_now()
    record['duration_seconds'] = round(elapsed, 3)
    record['steps'] = step_timings
    record['execution'] = execution
    record['ccache'] = check_ccache_status(check.name, steps)
    log_sha256 = None
    if (config.OUT / f'{check.name}.log').is_file():
        log_file = (config.OUT / f'{check.name}.log').resolve()
        record['log_path'] = str(log_file)
        log_sha256 = state._file_sha256(log_file)
    if record['status'] == 'passed' and covered:
        if check.artifacts_dir:
            digest = state.artifacts_digest(check)
            if digest is not None:
                state_entry['artifacts_fingerprint'] = covered
                state_entry['artifacts_digest'] = digest
        pass_entry = {
            'execution': execution,
            'compiler_crash_retried': retried,
            'log_path': record['log_path'],
            'log_sha256': log_sha256,
        }
        if passes_file is not None:
            if state._after_artifacts_fresh(check, worktree_state):
                try:
                    state.record_shared_pass(check.name, covered, pass_entry, path=passes_file)
                    with state._SHARED_PASSES_THREAD_LOCK:
                        shared_passes.setdefault(check.name, {})[covered] = pass_entry
                except (OSError, TimeoutError) as error:
                    report._console_print(f'  warning: could not record shared pass for {check.name}: {error}')
            else:
                report._console_print(
                    f'  note: not sharing {check.name} pass (stale or missing upstream artifacts in this worktree)')
        else:
            state_entry.update({'result': 'pass', 'fingerprint': covered, **pass_entry})
    try:
        with state._WORKTREE_STATE_LOCK:
            worktree_state[check.name] = state_entry
            snapshot = dict(worktree_state)
            state.save_worktree_state(state_file, snapshot)
    except OSError as error:
        report._console_print(f'  warning: could not save worktree state for {check.name}: {error}')
    line = report._format_check_line(check.name, result, record, seconds)
    return line, detail, record['status'] == 'passed'


def apply_static_item(item, records, report_doc):
    check, _, covered, result, reused_entry, from_shared = item
    record = records[check.name]
    record['input_fingerprint'] = covered
    seconds = ''
    if result == 'reused':
        record['status'] = 'reused'
        execution = reused_entry.get('execution')
        record['execution'] = execution if isinstance(execution, dict) else None
        retried = reused_entry.get('compiler_crash_retried')
        record['compiler_crash_retried'] = retried if isinstance(retried, bool) else None
        candidate = None
        if from_shared:
            raw_candidate = reused_entry.get('log_path')
            if isinstance(raw_candidate, str) and raw_candidate and Path(raw_candidate).is_file():
                candidate = raw_candidate
        else:
            local_log = config.OUT / f'{check.name}.log'
            if local_log.is_file():
                candidate = str(local_log.resolve())
        if candidate is not None:
            expected_sha = reused_entry.get('log_sha256')
            if not isinstance(expected_sha, str) or not expected_sha or state._file_sha256(Path(candidate)) == expected_sha:
                record['log_path'] = candidate
        result = 'pass (unchanged)'
        current_wt = (report_doc['source'].get('worktree')
                      if isinstance(report_doc.get('source'), dict) else None) or str(config.ROOT.resolve())
        seconds = report.format_reused_note(record['execution'], current_wt)
    elif result and result.startswith('UNAVAILABLE'):
        record['status'] = 'unavailable'
        record['failure_reason'] = result.partition(': ')[2]
    line = report._format_check_line(check.name, result, record, seconds)
    return line, record['status'] == 'reused'
