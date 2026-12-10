import json
import subprocess
import unittest
from unittest.mock import patch

from bench import CliError, Device, run_json


def completed(code=0, stderr='', **fields):
    return subprocess.CompletedProcess([], code, json.dumps(dict(ok=code == 0, **fields)), stderr)


@patch('bench.cli.subprocess.run')
class CliTest(unittest.TestCase):
    def setUp(self):
        self.device = Device('cli', 'tcp://127.0.0.1:1234')

    @patch('bench.cli.time.sleep')
    def test_retries_only_definite_no_effect(self, sleep, run):
        run.side_effect = [completed(5, result=5, detail=15), completed(data={'changed': True})]
        self.assertEqual(self.device('set', '0:0:4=100'), {'changed': True})
        self.assertEqual(run.call_count, 2)
        sleep.assert_called_once_with(.02)

        run.reset_mock(side_effect=True)
        run.side_effect = [completed(5, result=5, detail=42), completed(data={'armed': True})]
        self.assertEqual(self.device('arm'), {'armed': True})
        self.assertEqual(run.call_count, 2)

        run.reset_mock(side_effect=True)
        run.return_value = completed(5, result=5, detail=42)
        with self.assertRaises(CliError):
            self.device('disarm')
        run.assert_called_once()

        run.reset_mock(side_effect=True)
        run.return_value = completed(5, result=5, detail=14)
        with self.assertRaises(CliError):
            self.device('action', '112:0:770')
        run.assert_called_once()

    def test_timeout_is_uncertain(self, run):
        run.side_effect = subprocess.TimeoutExpired('cli set', 30, stderr=b'partial stderr')
        with self.assertRaisesRegex(CliError, 'outcome unknown') as raised:
            self.device('set', '0:0:4=100')
        self.assertEqual(raised.exception.command, ('set', '0:0:4=100'))
        self.assertIsNone(raised.exception.exit_code)
        self.assertEqual(raised.exception.stderr_tail, 'partial stderr')
        run.assert_called_once()

    def test_invalid_mutation_reply_is_not_retried(self, run):
        run.return_value = subprocess.CompletedProcess([], 0, '{', 'x' * 1100)
        with self.assertRaises(CliError) as raised:
            self.device.refused('bench-stall', 0, 10)
        self.assertEqual(raised.exception.exit_code, 0)
        self.assertIsNone(raised.exception.envelope)
        self.assertEqual(raised.exception.stderr_tail, 'x' * 1000)
        run.assert_called_once()

    def test_refused_uses_one_invocation(self, run):
        run.return_value = completed(5, result=7, detail=42)
        self.assertTrue(self.device.refused('arm'))
        run.assert_called_once()

    def test_utf8_and_timeouts(self, run):
        run.return_value = subprocess.CompletedProcess([], 0, '{"ok":true,"data":{"name":"é 🚗"}}', '')
        self.assertEqual(self.device('info')['name'], 'é 🚗')
        self.assertEqual(run.call_args.kwargs['encoding'], 'utf-8')
        self.assertEqual(run.call_args.kwargs['timeout'], 30)
        self.device('ota-upload', 'app.bin', timeout=360)
        self.assertEqual(run.call_args.kwargs['timeout'], 360)

    @patch('bench.cli.time.sleep')
    def test_connect_retries_only_transient_errors(self, sleep, run):
        run.side_effect = [completed(3), completed(4), completed(6, error='device reboot during request'),
                           completed(data={'ready': True}), completed(6, error='invalid reply')]
        self.assertEqual(self.device.connect(probe='ota-status'), {'ready': True})
        self.assertEqual([call.args[0][-1] for call in run.call_args_list], ['ota-status'] * 4)
        self.assertEqual(sleep.call_count, 3)
        with self.assertRaises(CliError) as raised:
            self.device.connect()
        self.assertEqual(raised.exception.envelope['error'], 'invalid reply')
        self.assertEqual(run.call_count, 5)
        run.side_effect = None
        run.return_value = completed(5, result=5, detail=15)
        with self.assertRaises(CliError):
            self.device.connect()
        self.assertEqual(run.call_count, 6)

    @patch('bench.cli.time.sleep')
    def test_reboot_polls_without_reissuing(self, sleep, run):
        run.side_effect = [completed(), completed(), completed(3), completed(data={'booted': True})]
        self.assertEqual(self.device.reboot(), {'booted': True})
        self.assertEqual([call.args[0][-1] for call in run.call_args_list], ['save', 'reboot', 'info', 'info'])
        run.reset_mock(side_effect=True)
        for rejection in (completed(4), completed(5, result=5, detail=15)):
            run.reset_mock()
            run.return_value = rejection
            with self.assertRaises(CliError):
                self.device.reboot(save=False)
            self.assertEqual([call.args[0][-1] for call in run.call_args_list], ['reboot'])

    def test_frames_and_run_json_parse_ndjson(self, run):
        run.return_value = subprocess.CompletedProcess(
            [], 0, '{"ok":true,"data":{"status":1}}\n\n{"ok":true,"data":{"status":2}}\n', '')
        self.assertEqual(self.device.frames('status', 2), [{'status': 1}, {'status': 2}])
        self.assertEqual(run.call_args.args[0][-2:], ['status', '2'])
        self.assertEqual(run_json('cli', self.device.endpoint, 'status', 2, timeout=35),
                         [{'ok': True, 'data': {'status': 1}}, {'ok': True, 'data': {'status': 2}}])
