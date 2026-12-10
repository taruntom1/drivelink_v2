"""Offline fixtures for Phase 7 report handling and layout recovery."""

from contextlib import redirect_stderr, redirect_stdout
from io import StringIO
import json
from pathlib import Path
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import Mock, call, patch

import aux_hil_bench as bench
from bench.lock import LOCK_ENV
from bench.tests.fakes import BenchCli


class HilCli(BenchCli):
    def __call__(self, op, *args):
        if op == 'capture-status':
            return {'state': 'idle', 'configured': False}
        if op == 'status':
            return {'arm_state': 0, 'flags': 0}
        return super().__call__(op, *args)


class ConsoleTest(unittest.TestCase):
    def test_aux_stats_ignore_partial_lines_and_keep_sample_series(self):
        parsed = bench.parse_console(
            'driver: transfers=1 stack_free link=2048 stats=1030\n'
            'aux link: cyc_good=50 trips=0 latched=0 max_service_us=66\n'
            'aux control: ticks=800 missed=0 max_lateness_us=25 timer_errors=0\n'
            'aux driver: transfers=50 nss_falls=50 hal_open_fail=0 stack_free link=1500 stats=1200\n'
            'aux link: cyc_good=60 trips=1 latched=1 max_service_us=82\n'
            'aux control: ticks=900 missed=0 max_lateness_us=25 timer_err\n'
            'aux driver: transfers=60 hal_open_fail=0 stack_free link=1500'
        )
        self.assertEqual([s['trips'] for s in parsed['link']], [0, 1])
        self.assertEqual([s['transfers'] for s in parsed['driver']], [50])
        self.assertEqual(parsed['control'], [dict(ticks=800, missed=0, max_lateness_us=25, timer_errors=0)])

    def test_missing_or_small_stack_samples(self):
        with self.assertRaises(bench.Pending):
            bench.parse_console('aux link: cyc_good=50 max_service_us=66\n')
        with self.assertRaisesRegex(RuntimeError, 'below gate'):
            bench.parse_main_stacks('Stack high-water: main 1024 bytes free\n'
                                    'Stack high-water: core_loop_0 1400 bytes free', ['core_loop_0'])


class EvidenceTest(unittest.TestCase):
    def test_event_log_ignores_only_partial_final_line(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / 'events.ndjson'
            path.write_text('{"ok":true,"data":{"timestamp_us":1}}\n{"ok":true,"data":', encoding='utf-8')
            self.assertEqual(bench.read_events(path), [{'timestamp_us': 1}])
            path.write_text('{"ok":false,"error":"serial"}\n', encoding='utf-8')
            with self.assertRaisesRegex(RuntimeError, 'serial'):
                bench.read_events(path)

    def test_record_runtime_is_sampled_one_tick_after_trigger(self):
        capture = dict(trigger_index=1, trigger_timestamp_us=10000, period_us=1000,
                       rows=[dict(typed_values=[40]), dict(typed_values=[42]), dict(typed_values=[64])])
        self.assertEqual(bench.record_tick_runtime(capture, 10032), 64)
        with self.assertRaisesRegex(RuntimeError, 'did not align'):
            bench.record_tick_runtime(capture, 12000)

    def test_missing_waveform_then_offline_review(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            args = SimpleNamespace(out=root, case='servo', transport='i2c', node=0x29, servo_mode='stop_pwm')
            report = dict(case='servo', transport='i2c', node=0x29, servo_mode='stop_pwm',
                          verdict='pending', restored=True, device_checks_complete=True)
            bench.write_json(root / 'report.json', report)
            with patch.object(bench, 'checkpoint', side_effect=bench.Pending('missing evidence')):
                with self.assertRaises(bench.Pending):
                    bench.measure_waveform(args, report)
            self.assertTrue((root / 'wave-template.json').is_file())
            measurement = bench.read_json(root / 'wave-template.json')
            measurement.update(trace='capture.csv', frequency_hz=50, command_us=1659, fallback_us=1500)
            bench.write_json(root / 'wave.json', measurement)
            self.assertEqual(bench.main(['--review', directory]), 2)
            (root / 'capture.csv').write_text('time_us,servo_gpio\n1,0\n', encoding='utf-8')
            self.assertEqual(bench.main(['--review', directory]), 1)
            measurement['fallback_us'] = 0
            bench.write_json(root / 'wave.json', measurement)
            self.assertEqual(bench.main(['--review', directory]), 0)
            self.assertEqual(bench.read_json(root / 'report.json')['verdict'], 'pass')

    def test_incomplete_device_run_cannot_pass_by_offline_review(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root / 'report.json').write_text(json.dumps({'verdict': 'pending', 'restored': True}))
            with self.assertRaisesRegex(RuntimeError, 'completed, restored'):
                bench.main(['--review', directory])


class RecoveryTest(unittest.TestCase):
    def setUp(self):
        directory = self.enterContext(tempfile.TemporaryDirectory())
        lock_path = Path(directory).resolve() / 'bench.lock'
        self.enterContext(patch.dict('os.environ', {LOCK_ENV: str(lock_path)}))

    def test_drive_sends_values_before_prefix_only_keepalives(self):
        cli = Mock()
        args = SimpleNamespace(transport='spi', case='motor')
        runner = bench.Bench(cli, args, {})
        runner.loop = 0
        runner.drive(['38:0:512'], [.5], 2)
        self.assertEqual(cli.call_args_list, [
            call('cmd-config', 0, 0, '38:0:512'), call('arm'),
            call('cmd-send', 0, 0, .5), call('keepalive', 0, 20, 100),
        ])

    def test_pair_setup_separates_pending_modules_and_live_settings(self):
        writes, instances = [], []

        def command(op, *args):
            if op == 'add':
                kind, label, loop = args
                instances.append(dict(type=kind, instance=0, label=label, loop=loop, state=0))
                return {'instance': 0}
            if op == 'set':
                writes.append(args)
            elif op in ('get-pending', 'get'):
                return {'typed_values': [0] * len(args)}
            elif op == 'instances':
                return instances

        def assignments(_cli, kind, instance, **params):
            return [f'{kind}:{instance}:{name}={value}' for name, value in params.items()]

        cli = Mock(side_effect=command)
        info = HilCli().info
        cli.reboot.return_value = info
        args = SimpleNamespace(transport='i2c', case='steady', node=0x28, servo_mode='hold_park')
        with patch.object(bench, 'assignments', assignments):
            bench.Bench(cli, args, {}).configure(info)
        self.assertEqual(len(writes), 2)
        self.assertEqual({item.split(':')[0] for item in writes[0]}, {'65', '72', '38'})
        self.assertEqual(writes[1], ('5:1:1=100', '0:0:4=1000'))
        self.assertEqual(cli.call_args.args[:4], ('sub-config', 0, 1, 5))
        self.assertIn('72:0:256', cli.call_args.args)
        self.assertIn('5:1:258', cli.call_args.args)

    def test_interrupt_restores_saved_layout(self):
        with tempfile.TemporaryDirectory() as directory, redirect_stdout(StringIO()):
            cli = HilCli()
            path = Path(directory) / 'recovery.json'
            audit = {}
            with self.assertRaises(KeyboardInterrupt):
                with bench.saved_layout(cli, path, audit, [(bench.LINK, 'hil_node')], 'test-board'):
                    cli.pending.append(dict(type=bench.LINK, instance=0, loop=0, label='hil_node', state=0))
                    cli('set', '5:0:1=500')
                    cli.reboot()
                    raise KeyboardInterrupt
            self.assertEqual(cli.running, cli.original)
            self.assertEqual(cli.values, cli.original_values)
            self.assertTrue(audit['restored'])
            self.assertFalse(path.exists())

    def test_stack_setting_is_restored_separately_from_live_settings(self):
        class SeparateDomains(HilCli):
            def __call__(self, op, *args):
                if op == 'set' and any(a.startswith('5:0:5=') for a in args):
                    self.assert_single_setting(args)
                return super().__call__(op, *args)

            @staticmethod
            def assert_single_setting(args):
                if len(args) != 1:
                    raise RuntimeError(f'mixed pending and live writes: {args}')

        with tempfile.TemporaryDirectory() as directory:
            cli = SeparateDomains()
            original = {'5:0:5': 4096, bench.STACK_LOG_PERIOD: 30}
            cli.values.update(original)
            path = Path(directory) / 'recovery.json'
            with bench.saved_layout(cli, path, {}, [], 'test-board', tuple(original), ('5:0:5',)):
                cli('set', '5:0:5=3072')
                cli('set', f'{bench.STACK_LOG_PERIOD}=1')
            self.assertEqual({ref: cli.values[ref] for ref in original}, original)
            self.assertFalse(path.exists())

    def test_offline_cleanup_retains_recovery_and_primary_failure(self):
        with tempfile.TemporaryDirectory() as directory, redirect_stderr(StringIO()) as errors:
            cli = HilCli()
            path = Path(directory) / 'recovery.json'
            audit = {}
            with self.assertRaisesRegex(RuntimeError, 'stimulus failed') as failure:
                with bench.saved_layout(cli, path, audit, [], 'test-board'):
                    cli.offline = True
                    raise RuntimeError('stimulus failed')
            self.assertFalse(audit['restored'])
            self.assertTrue(path.exists())
            self.assertIn('Cleanup also failed', failure.exception.__notes__[0])
            self.assertIn('--restore', errors.getvalue())

    def test_wrong_board_preserves_existing_recovery(self):
        with tempfile.TemporaryDirectory() as directory:
            cli = HilCli()
            path = Path(directory) / 'recovery.json'
            path.write_text('retain me', encoding='utf-8')
            with self.assertRaisesRegex(RuntimeError, 'Recovery record retained'):
                with bench.saved_layout(cli, path, {}, [], 'another-board'):
                    self.fail('must never run the stimulus')
            self.assertEqual(path.read_text(encoding='utf-8'), 'retain me')


if __name__ == '__main__':
    unittest.main()
