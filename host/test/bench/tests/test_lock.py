"""Tests for bench.lock."""
import json
import os
from pathlib import Path
import socket
import tempfile
import unittest

from bench.lock import BenchLock, BenchLockError, LockInfo, _pid_alive, read_lock


class BenchLockTest(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.lock_path = Path(folder.name) / 'hil' / 'bench.lock'

    def test_acquire_and_release_round_trip(self):
        with BenchLock(self.lock_path, command='hil-test') as lock:
            self.assertTrue(self.lock_path.is_file())
            owner = read_lock(self.lock_path)
            self.assertEqual(owner, lock.info)
            self.assertEqual(owner.pid, os.getpid())
            self.assertEqual(owner.command, 'hil-test')
            self.assertIsNone(lock.stale_takeover)
        self.assertFalse(self.lock_path.exists())
        self.assertIsNone(read_lock(self.lock_path))

    def test_live_pid_contention_raises(self):
        with BenchLock(self.lock_path, command='first'):
            second = BenchLock(self.lock_path, command='second', pid_alive=lambda _pid: True)
            with self.assertRaises(BenchLockError) as caught:
                second.acquire()
            self.assertIsNotNone(caught.exception.owner)
            self.assertEqual(caught.exception.owner.command, 'first')
        self.assertFalse(self.lock_path.exists())

    def test_foreign_host_lock_is_never_stolen(self):
        self.lock_path.parent.mkdir(parents=True, exist_ok=True)
        foreign = LockInfo(pid=999999, host='other-bench-host', command='manual', started='2026-12-08T00:00:00Z')
        self.lock_path.write_text(json.dumps(foreign.to_dict()), encoding='utf-8')
        lock = BenchLock(self.lock_path, pid_alive=lambda _pid: False)
        with self.assertRaises(BenchLockError) as caught:
            lock.acquire()
        self.assertEqual(caught.exception.owner, foreign)
        self.assertEqual(read_lock(self.lock_path), foreign)

    def test_stale_same_host_pid_is_taken_over_with_note(self):
        self.lock_path.parent.mkdir(parents=True, exist_ok=True)
        stale = LockInfo(pid=424242, host=socket.gethostname(), command='crashed-run', started='2026-12-08T00:00:00Z')
        self.lock_path.write_text(json.dumps(stale.to_dict()), encoding='utf-8')
        with BenchLock(self.lock_path, command='fresh', pid_alive=lambda pid: pid != 424242) as lock:
            self.assertIsNotNone(lock.stale_takeover)
            self.assertEqual(lock.stale_takeover['reason'], 'stale_pid')
            self.assertEqual(lock.stale_takeover['previous'], stale.to_dict())
            self.assertEqual(read_lock(self.lock_path).command, 'fresh')

    def test_corrupt_lock_fails_closed(self):
        self.lock_path.parent.mkdir(parents=True, exist_ok=True)
        self.lock_path.write_text('{broken', encoding='utf-8')
        with self.assertRaisesRegex(BenchLockError, 'corrupt bench lock'):
            BenchLock(self.lock_path, command='recover').acquire()
        self.assertEqual(self.lock_path.read_text(), '{broken')

    def test_release_does_not_unlink_replaced_lock(self):
        lock = BenchLock(self.lock_path, command='mine')
        lock.acquire()
        other = LockInfo(pid=123, host='other-host', command='other', started='2026-12-08T01:00:00Z')
        self.lock_path.write_text(json.dumps(other.to_dict()), encoding='utf-8')
        lock.release()
        self.assertEqual(read_lock(self.lock_path), other)

    def test_current_process_is_alive(self):
        self.assertTrue(_pid_alive(os.getpid()))
        self.assertFalse(_pid_alive(0))
        self.assertFalse(_pid_alive(-1))


if __name__ == '__main__':
    unittest.main()
