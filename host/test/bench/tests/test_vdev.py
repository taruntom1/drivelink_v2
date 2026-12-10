from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

from bench import Vdev


FAKE = """\
from pathlib import Path
import sys
import time

args = sys.argv[1:]
state = Path(args[args.index('--state') + 1])
if '--bad' in args:
    print('startup diagnostic', file=sys.stderr, flush=True)
    print('BOGUS', flush=True)
else:
    if '--restart' in args:
        assert (state / 'marker').read_text() == 'saved'
    else:
        (state / 'marker').write_text('saved')
    print('READY tcp://127.0.0.1:1234', flush=True)
time.sleep(30)
"""


class VdevTest(unittest.TestCase):
    def setUp(self):
        directory = self.enterContext(tempfile.TemporaryDirectory())
        self.script = Path(directory) / 'fake_vdev.py'
        self.script.write_text(FAKE, encoding='utf-8')
        self.children = []
        popen = subprocess.Popen

        def start(argv, **kwargs):
            child = popen([sys.executable, *argv], **kwargs)
            self.children.append(child)
            return child

        self.launch = self.enterContext(patch('bench.vdev.subprocess.Popen', side_effect=start))

    def test_restart_keeps_state_and_exit_kills(self):
        with Vdev(self.script) as vdev:
            self.assertEqual(vdev.endpoint, 'tcp://127.0.0.1:1234')
            state = vdev.state
            vdev.restart('--restart')
            self.assertEqual(vdev.state, state)
            self.assertIsNotNone(self.children[0].poll())
            self.assertIsNone(self.children[1].poll())
            self.assertEqual(self.launch.call_args.args[0][1:], ['--port', '0', '--state', str(state), '--restart'])
        self.assertIsNotNone(self.children[1].poll())
        self.assertFalse(state.exists())

    def test_bad_ready_includes_stderr_and_stops_process(self):
        with self.assertRaisesRegex(AssertionError, 'BOGUS.*startup diagnostic'):
            with Vdev(self.script, '--bad'):
                self.fail('bad READY line accepted')
        self.assertIsNotNone(self.children[0].poll())
