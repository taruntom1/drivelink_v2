from pathlib import Path
import sys
import tempfile
from threading import Event
from types import SimpleNamespace
import unittest
from unittest.mock import Mock, patch

from bench import capture


class ConsoleTest(unittest.TestCase):
    def setUp(self):
        self.serial = Mock(port=None, dtr=True, rts=True, in_waiting=0)
        self.serial.__enter__ = Mock(return_value=self.serial)
        self.serial.__exit__ = Mock(return_value=False)
        self.opened = []
        self.serial.open.side_effect = lambda: self.opened.append(
            (self.serial.port, self.serial.dtr, self.serial.rts))
        self.factory = Mock(return_value=self.serial)
        self.enterContext(patch.dict(sys.modules, {'serial': SimpleNamespace(Serial=self.factory)}))

    def test_capture_streams_and_stops_on_event(self):
        stop = Event()
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / 'console.log'

            def read(_):
                if not path.read_bytes():
                    return b'first\n'
                self.assertEqual(path.read_bytes(), b'first\n')
                stop.set()
                return b'last\xff'

            self.serial.read.side_effect = read
            self.assertEqual(capture('COM4', path=path, stop=stop), 'first\nlast�')
            self.assertEqual(path.read_bytes(), b'first\nlast\xff')
            self.assertEqual(self.serial.read.call_count, 2)
            with self.assertRaises(FileExistsError):
                capture('COM4', seconds=1, path=path)
            self.assertEqual(path.read_bytes(), b'first\nlast\xff')
        self.assertEqual(self.opened, [('COM4', False, False)] * 2)
        self.factory.assert_called_with(baudrate=115200, timeout=.2)
        self.assertEqual(self.serial.__exit__.call_count, 2)

    def test_capture_stops_at_deadline(self):
        self.serial.read.return_value = b'mark\n'
        self.serial.in_waiting = 5
        with patch('bench.console.time.monotonic', side_effect=[10, 10, 11]):
            self.assertEqual(capture('COM4', seconds=1, stop=Event()), 'mark\n')
        self.serial.read.assert_called_once_with(5)
        self.serial.__exit__.assert_called_once()
