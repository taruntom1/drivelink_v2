"""Tests for subprocess step execution, compiler-crash retries, and warning checks."""
import ctypes
import os
from pathlib import Path
import signal
import sys
import tempfile
import time
import unittest
from unittest import mock

from ._helpers import TOOLS_DIR  # noqa: F401
from validation import config, runner


class RunTest(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.out = Path(folder.name)
        patch = mock.patch.object(config, 'OUT', self.out)
        patch.start()
        self.addCleanup(patch.stop)
        self.build = self.out / 'build'
        self.build.mkdir()
        (self.build / 'old.obj').write_text('compiled earlier')
        self.check = config.Check('demo', '', None, build_dir=self.build)

    def run_python(self, code, previous):
        step = config.Step('compile', [sys.executable, '-c', code], cwd=self.out, warning_free=True)
        return runner.run_check(self.check, [step], previous, verbose=False)

    # A stand-in compiler that crashes while `flag` does not exist yet.
    CRASH = ("import pathlib, sys; flag = pathlib.Path('crashed')\n"
             "if {always} or not flag.exists():\n"
             "    flag.touch(); print('x.c:7:1: internal compiler error: Segmentation fault'); sys.exit(1)\n"
             "print('linked')")

    def test_a_compiler_crash_is_retried_once_and_reported(self):
        self.assertTrue(self.run_python(self.CRASH.format(always=False), {}))
        log = (self.out / 'demo.log').read_text()
        self.assertIn('running this step once more', log)
        self.assertIn('linked', log)

    def test_a_compiler_crash_that_repeats_fails(self):
        with self.assertRaises(config.Failed) as caught:
            self.run_python(self.CRASH.format(always=True), {})
        crashes = [line for line in (self.out / 'demo.log').read_text().splitlines()
                   if line.startswith('x.c:7:1: internal compiler error')]
        self.assertEqual(len(crashes), 2)
        self.assertFalse(caught.exception.warned)

    def test_a_run_without_a_crash_reports_no_retry(self):
        self.assertFalse(self.run_python("print('ok')", {}))

    def test_a_warning_fails_the_step_and_marks_the_run(self):
        with self.assertRaises(config.Failed) as caught:
            self.run_python("print('a.c:1:2: warning: unused variable')", {})
        self.assertTrue(caught.exception.warned)
        self.assertIn('a.c:1:2', caught.exception.detail)
        self.assertIn('a.c:1:2', (self.out / 'demo.log').read_text())

    def test_the_run_after_a_warning_starts_from_an_empty_build_dir(self):
        self.run_python("print('ok')", {'result': 'fail', 'warned': True})
        self.assertFalse(self.build.exists())

    def test_other_runs_keep_the_build_dir(self):
        self.run_python("print('ok')", {'result': 'fail', 'warned': False})
        self.assertTrue((self.build / 'old.obj').exists())

    def test_a_failing_command_reports_the_end_of_its_output(self):
        with self.assertRaises(config.Failed) as caught:
            self.run_python("import sys; print('boom'); sys.exit(3)", {})
        self.assertFalse(caught.exception.warned)
        self.assertIn('exit 3', str(caught.exception))
        self.assertIn('boom', caught.exception.detail)

    def test_run_check_records_step_timings_in_order(self):
        steps = [
            config.Step('first', [sys.executable, '-c', "print('one')"], cwd=self.out),
            config.Step('second', [sys.executable, '-c', "print('two')"], cwd=self.out, kind='build'),
        ]
        timings = []
        self.assertFalse(runner.run_check(self.check, steps, {}, verbose=False, timings=timings))
        self.assertEqual([item['title'] for item in timings], ['first', 'second'])
        self.assertEqual([item['kind'] for item in timings], ['test', 'build'])
        for item in timings:
            self.assertLessEqual(item['started_at'], item['finished_at'])
            self.assertGreaterEqual(item['duration_seconds'], 0)

    def test_run_check_records_timings_up_to_failing_step(self):
        steps = [
            config.Step('first', [sys.executable, '-c', "print('one')"], cwd=self.out),
            config.Step('boom', [sys.executable, '-c', "import sys; sys.exit(2)"], cwd=self.out),
            config.Step('after', [sys.executable, '-c', "print('never')"], cwd=self.out),
        ]
        timings = []
        with self.assertRaises(config.Failed):
            runner.run_check(self.check, steps, {}, verbose=False, timings=timings)
        self.assertEqual([item['title'] for item in timings], ['first', 'boom'])
        for item in timings:
            self.assertEqual(item['kind'], 'test')
            self.assertLessEqual(item['started_at'], item['finished_at'])
            self.assertGreaterEqual(item['duration_seconds'], 0)

    def test_run_check_records_single_entry_on_compiler_crash_retry(self):
        step = config.Step('compile', [sys.executable, '-c', self.CRASH.format(always=False)],
                           cwd=self.out, warning_free=True, kind='build')
        timings = []
        self.assertTrue(runner.run_check(self.check, [step], {}, verbose=False, timings=timings))
        self.assertEqual(len(timings), 1)
        self.assertEqual(timings[0]['title'], 'compile')
        self.assertEqual(timings[0]['kind'], 'build')
        self.assertGreaterEqual(timings[0]['duration_seconds'], 0)

    def test_exit_does_not_wait_for_a_descendant_holding_stdout(self):
        code = ("import subprocess, sys; "
                "child = subprocess.Popen([sys.executable, '-c', 'import time; time.sleep(20)']); "
                "print('CHILD', child.pid, flush=True); print('failed', end='', flush=True); sys.exit(3)")
        started = time.monotonic()
        try:
            with self.assertRaises(config.Failed) as caught:
                self.run_python(code, {})
            self.assertIn('failed', caught.exception.detail)
            self.assertLess(time.monotonic() - started, 5)
        finally:
            for line in (self.out / 'demo.log').read_text().splitlines():
                if line.startswith('CHILD '):
                    child_pid = int(line.split()[1])
                    if os.name == 'nt':
                        # TerminateProcess is asynchronous. Retain a waitable
                        # handle until the child releases its working directory.
                        kernel = ctypes.WinDLL('kernel32', use_last_error=True)
                        kernel.OpenProcess.restype = ctypes.c_void_p
                        kernel.TerminateProcess.argtypes = [ctypes.c_void_p, ctypes.c_uint]
                        kernel.WaitForSingleObject.argtypes = [ctypes.c_void_p, ctypes.c_uint]
                        kernel.CloseHandle.argtypes = [ctypes.c_void_p]
                        child = kernel.OpenProcess(0x100001, False, child_pid)
                        if not child:
                            if ctypes.get_last_error() == 87:  # already exited
                                continue
                            raise ctypes.WinError(ctypes.get_last_error())
                        try:
                            if not kernel.TerminateProcess(child, 1):
                                error = ctypes.get_last_error()
                                if kernel.WaitForSingleObject(child, 0) != 0:
                                    raise ctypes.WinError(error)
                            self.assertEqual(kernel.WaitForSingleObject(child, 5000), 0)
                        finally:
                            kernel.CloseHandle(child)
                        continue
                    try:
                        os.kill(child_pid, signal.SIGTERM)
                    except ProcessLookupError:
                        pass
