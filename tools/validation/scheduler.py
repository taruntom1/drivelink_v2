"""Work-plan resolution, serial execution, and concurrent check scheduler."""
import contextlib
import os
import threading

from . import checks, config, report, runner, state


class _CheckStepGate:
    """Coordinate step build/test slots for one check, using a pre-reserved first slot."""

    def __init__(self, cond, can_acquire, reserve, release, first_kind, on_fail=None):
        self._cond = cond
        self._can_acquire = can_acquire
        self._reserve = reserve
        self._release = release
        self._first_unused = first_kind
        self._on_fail = on_fail

    @contextlib.contextmanager
    def __call__(self, kind, *, first=False):
        with self._cond:
            if first and self._first_unused is not None:
                self._first_unused = None
            else:
                while not self._can_acquire(kind):
                    self._cond.wait()
                self._reserve(kind)
        try:
            yield
        except BaseException:
            with self._cond:
                if self._on_fail is not None:
                    self._on_fail()
                self._release(kind)
            raise
        else:
            with self._cond:
                self._release(kind)

    def release_unused(self, *, mark_failed=False):
        with self._cond:
            if mark_failed and self._on_fail is not None:
                self._on_fail()
            if self._first_unused is not None:
                kind = self._first_unused
                self._first_unused = None
                self._release(kind)


def _effective_locks(check):
    """Return lock names for `check`, adding `win-deps` when sharing DRIVELINK_DEPS_CACHE."""
    locks = set(check.locks)
    if config.WINDOWS and os.environ.get('DRIVELINK_DEPS_CACHE') and check.name in ('host-win', 'installer'):
        locks.add('win-deps')
    return locks


def resolve_work_plan(chosen, jobs, force, worktree_state, shared_passes, current_wt):
    """Plan every selected check upfront, reusing cached passes except stale upstream artifacts."""
    work = []
    for check in (c for c in checks.CHECKS if c.name in chosen):
        covered = state.fingerprint(check)
        previous = worktree_state.get(check.name) if isinstance(worktree_state.get(check.name), dict) else {}
        if not force and covered:
            hit = state.lookup_shared_pass(shared_passes, check.name, covered)
            if hit is not None:
                work.append((check, None, covered, 'reused', hit, True))
                continue
            if previous.get('result') == 'pass' and previous.get('fingerprint') == covered:
                work.append((check, None, covered, 'reused', previous, False))
                continue
        try:
            work.append((check, check.plan(str(jobs)), covered, None, None, False))
        except config.Unavailable as missing:
            work.append((check, None, covered, f'UNAVAILABLE: {missing}', None, False))

    # Reused upstream dependencies from another worktree (or with missing/stale
    # local artifacts) must run in this worktree before a to-run consumer check.
    work_index = {item[0].name: idx for idx, item in enumerate(work)}
    changed = True
    while changed:
        changed = False
        for check, _, _, result, _, _ in list(work):
            if result is not None:
                continue
            for dep_name in check.after:
                dep_idx = work_index.get(dep_name)
                if dep_idx is None:
                    continue
                dep_check, _, dep_covered, dep_result, dep_entry, dep_shared = work[dep_idx]
                if dep_result != 'reused':
                    continue
                dep_exec = dep_entry.get('execution') if isinstance(dep_entry, dict) else None
                dep_src = dep_exec.get('source') if isinstance(dep_exec, dict) else None
                dep_wt = dep_src.get('worktree') if isinstance(dep_src, dict) else None
                same_worktree = (not dep_shared) or (dep_wt == current_wt)
                dep_state = worktree_state.get(dep_name) if isinstance(worktree_state.get(dep_name), dict) else {}
                artifacts_ok = (not dep_check.artifacts_dir) or state._producer_artifacts_fresh(
                    dep_check, dep_state, dep_covered)
                if same_worktree and artifacts_ok:
                    continue
                try:
                    work[dep_idx] = (dep_check, dep_check.plan(str(jobs)), dep_covered, None, None, False)
                except config.Unavailable as missing:
                    work[dep_idx] = (dep_check, None, dep_covered, f'UNAVAILABLE: {missing}', None, False)
                changed = True
    return work


def run_serial(work, records, report_doc, worktree_state, state_file, passes_file, shared_passes,
               verbose, fail_fast, concurrency):
    """Run selected checks sequentially, returning formatted summary lines."""
    lines = []
    failed = False
    for item in work:
        check, _, covered, result, _, _ = item
        record = records[check.name]
        record['input_fingerprint'] = covered
        detail = ''
        if result is None and failed and fail_fast:
            line = report._format_check_line(check.name, 'not run (--fail-fast)', record, '')
            record['status'] = 'skipped_after_failure'
            ok = False
        elif result is None:
            print(f'  {check.name:<11} running...', flush=True)
            line, detail, ok = runner.execute_check_item(
                item, records, report_doc, worktree_state, state_file, passes_file, shared_passes,
                verbose, concurrency,
            )
        else:
            line, ok = runner.apply_static_item(item, records, report_doc)
        if not ok:
            failed = True
        lines.append(line)
        report._print_check_outcome(line, detail)
    return lines


def run_scheduled(work, records, report_doc, worktree_state, state_file, passes_file, shared_passes,
                  verbose, fail_fast, concurrency, max_builds):
    """Run selected checks under `concurrency` (`builds` or `full`), returning summary lines in `CHECKS` order."""
    summary_lines = {}
    selected_names = {check.name for check, *_ in work}
    cond = threading.Condition()
    active_locks = set()
    active_builds = 0
    test_active = False
    done = set()
    failed = False
    running = 0
    pending_indexed = []
    first_unavailable_idx = None

    for idx, item in enumerate(work):
        check, _, covered, result, _, _ = item
        if result is None:
            pending_indexed.append((idx, item))
            continue
        line, ok = runner.apply_static_item(item, records, report_doc)
        if not ok and first_unavailable_idx is None:
            first_unavailable_idx = idx
        summary_lines[check.name] = line
        report._print_check_outcome(line, '')
        done.add(check.name)

    pending = []
    for idx, item in pending_indexed:
        if fail_fast and first_unavailable_idx is not None and idx > first_unavailable_idx:
            check, _, covered, *_ = item
            record = records[check.name]
            record['input_fingerprint'] = covered
            record['status'] = 'skipped_after_failure'
            line = report._format_check_line(check.name, 'not run (--fail-fast)', record, '')
            summary_lines[check.name] = line
            report._print_check_outcome(line, '')
            done.add(check.name)
        else:
            pending.append(item)

    def can_acquire(kind):
        if kind == 'build':
            return active_builds < max_builds
        return (not test_active) if concurrency == 'builds' else True

    def reserve(kind):
        nonlocal active_builds, test_active
        if kind == 'build':
            active_builds += 1
        elif concurrency == 'builds':
            test_active = True

    def release(kind):
        nonlocal active_builds, test_active
        if kind == 'build':
            active_builds -= 1
        elif concurrency == 'builds':
            test_active = False
        cond.notify_all()

    def mark_failed():
        nonlocal failed
        failed = True

    threads = []
    line_prefix_tpl = '[{name}] ' if (verbose and not config.GROUPS) else ''

    def worker(item, gate):
        nonlocal running, failed
        check = item[0]
        runner._STEP_RUN_CONTEXT.step_gate = gate
        runner._STEP_RUN_CONTEXT.line_prefix = line_prefix_tpl.format(name=check.name)
        runner._STEP_RUN_CONTEXT.console_lock = report._CONSOLE_LOCK
        passed = False
        try:
            line, detail, passed = runner.execute_check_item(
                item, records, report_doc, worktree_state, state_file, passes_file, shared_passes,
                verbose, concurrency,
            )
            summary_lines[check.name] = line
            report._print_check_outcome(line, detail)
        except BaseException as error:
            if check.name not in summary_lines:
                reason = f'internal error: {error}'
                records[check.name]['status'] = 'failed'
                records[check.name]['failure_reason'] = reason
                line = report._format_check_line(check.name, f'FAIL: {reason}', records[check.name], '')
                summary_lines[check.name] = line
                report._print_check_outcome(line, '')
            if isinstance(error, (KeyboardInterrupt, SystemExit)):
                raise
        finally:
            for attr in ('step_gate', 'line_prefix', 'console_lock'):
                if hasattr(runner._STEP_RUN_CONTEXT, attr):
                    delattr(runner._STEP_RUN_CONTEXT, attr)
            gate.release_unused(mark_failed=not passed)
            with cond:
                active_locks.difference_update(_effective_locks(check))
                done.add(check.name)
                if not passed:
                    failed = True
                running -= 1
                cond.notify_all()

    with cond:
        while pending or running > 0:
            if fail_fast and failed and pending:
                for item in pending:
                    check, _, covered, *_ = item
                    record = records[check.name]
                    record['input_fingerprint'] = covered
                    record['status'] = 'skipped_after_failure'
                    line = report._format_check_line(check.name, 'not run (--fail-fast)', record, '')
                    summary_lines[check.name] = line
                    report._print_check_outcome(line, '')
                    done.add(check.name)
                pending.clear()
                continue
            dispatched = False
            remaining = []
            for item in pending:
                check, steps, *_ = item
                check_locks = _effective_locks(check)
                deps_ready = all(dep in done for dep in check.after if dep in selected_names)
                locks_free = not (check_locks & active_locks)
                first_kind = steps[0].kind if steps else None
                slot_ready = True if first_kind is None else can_acquire(first_kind)
                if not (fail_fast and failed) and deps_ready and locks_free and slot_ready:
                    active_locks.update(check_locks)
                    if first_kind is not None:
                        reserve(first_kind)
                    running += 1
                    dispatched = True
                    gate = _CheckStepGate(cond, can_acquire, reserve, release, first_kind,
                                          on_fail=mark_failed)
                    report._console_print(f'  {check.name:<11} running...')
                    thread = threading.Thread(target=worker, args=(item, gate),
                                              name=f'validate-{check.name}')
                    threads.append(thread)
                    thread.start()
                else:
                    remaining.append(item)
            pending = remaining
            if not dispatched:
                if running == 0 and pending:
                    stuck = ', '.join(item[0].name for item in pending)
                    raise RuntimeError(f'deadlocked check dependencies: {stuck}')
                if running > 0:
                    cond.wait()

    for thread in threads:
        thread.join()

    return [summary_lines[check.name] for check, *_ in work]
