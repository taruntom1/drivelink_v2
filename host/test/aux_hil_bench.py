"""Phase 7 two-devkit aux bench. See docs/bench.md before connecting outputs."""

import argparse
from concurrent.futures import ThreadPoolExecutor
from contextlib import contextmanager
from datetime import datetime, timezone
import json
import math
from pathlib import Path
import re
import subprocess
import sys
from threading import Event
import time

from aux_bus_bench import (I2C, SPI, assignments, recovery_instruction,
                           restore_layout, run as bare_board, save_recovery)
from aux_smoke import (AUX_PID, BLOCKS_ARM, CYCLIC, ENCODER, LINK, LINK_DOWN, LINK_LOST, MOTOR,
                       PID, SERVO, wait, wiring)
from motor_smoke import Device, preflight


TRANSPORTS = {
    'spi': (SPI, 1000, True, dict(cs0=10, mosi=11, sclk=12, miso=13, clock_hz=10_000_000)),
    'i2c': (I2C, 100, False, dict(port=0, sda=4, scl=5, clock_hz=400_000)),
}
CASES = ('bare', 'steady', 'closed-loop', 'hello', 'reset', 'reject', 'motor', 'servo', 'link-loss',
         'request-cut', 'watchdog', 'reversal', 'sda-held', 'sda-release', 'scl-held',
         'i2c-abort', 'peer', 'agent', 'ros')
I2C_ONLY = {'sda-held', 'sda-release', 'scl-held', 'i2c-abort', 'peer'}
SPI_ONLY = {'motor', 'reversal', 'ros'}
MOTION = {'motor', 'ros'}
FAULTS = {
    'link-loss': 'isolate the active bus from the aux while leaving the aux powered',
    'request-cut': 'open only the request path (MOSI on SPI, SDA on I2C)',
    'watchdog': 'interrupt valid commands without resetting or powering down the aux',
    'sda-held': 'hold SDA low with SCL released through an entire clear attempt, then release',
    'sda-release': 'hold SDA low and release it during the clear pulse train',
    'scl-held': 'hold SCL low through an entire clear attempt, then release',
    'i2c-abort': 'abort a transfer, leaving both lines released at the end of the abort',
}
STACK_MIN = 1024
STACK_LOG_PERIOD = '0:0:34'
CYCLE_COUNT = 10_000
DUTY_LIMIT = 0.2
PWM_HZ = 25_000
FAULT_REASON = 3
STATUS_FAULT = 2
SERVO_PIN = 8
SETTINGS = {'counts_per_rev', 'gear_ratio', 'vel_kp', 'vel_ki', 'pos_kp'}


class Pending(RuntimeError):
    """A required observation or an operator checkpoint is missing."""


def require(condition, message):
    if not condition:
        raise RuntimeError(message)


def checkpoint(message):
    if not sys.stdin.isatty():
        raise Pending(message)
    try:
        answer = input(f'{message} [Enter to continue, q to stop] ').strip()
    except EOFError as exc:
        raise Pending(message) from exc
    if answer:
        raise Pending(message)


def write_json(path, data):
    temporary = path.with_suffix('.tmp')
    temporary.write_text(json.dumps(data, indent=2, allow_nan=False) + '\n', encoding='utf-8')
    temporary.replace(path)


def read_json(path):
    return json.loads(path.read_text(encoding='utf-8'))


def cli_args(cli, *command):
    return [str(cli.cli_path), '--endpoint', cli.endpoint, '--json', *map(str, command)]


def read_events(path):
    events = []
    for line in path.read_text(encoding='utf-8').splitlines(keepends=True):
        if line.endswith('\n') and line.strip():
            frame = json.loads(line)
            require(frame['ok'], str(frame))
            if frame['data'] is not None:
                events.append(frame['data'])
    return events


def watch_samples(cli, *command):
    result = subprocess.run(cli_args(cli, *command), check=True, capture_output=True, text=True, timeout=10)
    samples = [json.loads(line) for line in result.stdout.splitlines() if line.strip()]
    require(samples and all(sample['ok'] for sample in samples), f'no valid samples from {command}')
    return [sample['data'] for sample in samples]


@contextmanager
def event_stream(cli, path):
    """The watcher owns COM3 during an operator-only stimulus."""
    with path.open('x', encoding='utf-8') as output, path.with_suffix('.err').open('x') as errors:
        process = subprocess.Popen(cli_args(cli, 'events', 1_000_000), stdout=output, stderr=errors)
        try:
            wait(lambda: path.stat().st_size or process.poll() is not None, 'event stream ready')
            require(process.poll() is None, 'CLI event stream exited before the stimulus')
            yield
            require(process.poll() is None, 'CLI event stream exited during the stimulus')
        finally:
            if process.poll() is None:
                process.terminate()
            process.wait(timeout=5)


def capture_console(port, path, seconds=None, stop=None):
    """Open the console with the spike's inactive DTR and RTS settings."""
    import serial

    console = serial.Serial(baudrate=115200, timeout=.2)
    console.port = port
    console.dtr = False
    console.rts = False
    with path.open('xb') as output, console:
        deadline = time.monotonic() + seconds if seconds is not None else math.inf
        while time.monotonic() < deadline and (stop is None or not stop.is_set()):
            output.write(console.read(max(1, console.in_waiting)))
            output.flush()
    return path.read_text(encoding='utf-8', errors='replace')


@contextmanager
def closed_loop_consoles(args):
    stop = Event()
    logs = {'main': args.out / 'main-console.log', 'aux': args.out / 'aux-console.log'}
    with ThreadPoolExecutor(max_workers=2) as threads:
        captures = [threads.submit(capture_console, port, logs[name], stop=stop)
                    for name, port in (('main', args.main_console), ('aux', args.aux_console))]
        try:
            wait(lambda: all(path.exists() for path in logs.values()) or any(f.done() for f in captures),
                 'stack and timing consoles to open')
            for capture in captures:
                if capture.done():
                    capture.result()
            yield logs
        finally:
            stop.set()
        for capture in captures:
            capture.result()


def console_sample(port, path):
    return parse_console(capture_console(port, path, 12))


def parse_console(raw):
    stats = {'link': [], 'driver': [], 'control': []}
    timing = r'aux control: ticks=(\d+) missed=(\d+) max_lateness_us=(\d+) timer_errors=(\d+)'
    for row in raw.splitlines():
        if match := re.fullmatch(timing, row):
            fields = ('ticks', 'missed', 'max_lateness_us', 'timer_errors')
            stats['control'].append(dict(zip(fields, map(int, match.groups()), strict=True)))
        match = re.fullmatch(r'aux (link|driver): (.+)', row)
        if match:
            fields = {k: int(v) for k, v in re.findall(r'(\w+)=(\d+)', match[2])}
            # Reads may start or stop mid-line. Require the final printed field.
            last = 'max_service_us' if match[1] == 'link' else 'stats'
            required = {'cyc_good', 'trips', 'latched'} if match[1] == 'link' else {'stats', 'link', 'hal_open_fail'}
            if re.search(rf'\b{last}=\d+$', match[2]) and required <= fields.keys():
                stats[match[1]].append(fields)
    if not stats['link'] or not stats['driver']:
        raise Pending('COM5 capture lacks complete aux link and driver samples')
    for row in stats['driver']:
        require(min(row['link'], row['stats']) > STACK_MIN, f'aux stack below gate: {row}')
    return stats


def motor_settings(path):
    if path is None:
        return dict(counts_per_rev=1440, gear_ratio=1, vel_kp=0, vel_ki=0, pos_kp=0)
    data = read_json(path)
    require(isinstance(data, dict) and data.keys() == SETTINGS, 'supply CPR, gear ratio and commissioned gains')
    for name, low, high in (('counts_per_rev', 1, 1_000_000), ('gear_ratio', .001, 10000),
                            ('vel_kp', 0, 1000), ('vel_ki', 0, 1000), ('pos_kp', 0, 1000)):
        value = data[name]
        require(type(value) in (int, float) and math.isfinite(value) and low <= value <= high,
                f'invalid motor setting {name}')
    require(data['vel_kp'] > 0 or data['vel_ki'] > 0, 'at least one velocity gain is needed')
    return data


def parse_main_stacks(raw, loops):
    stacks = {}
    for name, value in re.findall(r'Stack high-water:\s+(\S+)\s+(\d+) bytes free', raw):
        stacks[name] = min(stacks.get(name, int(value)), int(value))
    expected = {'main', *loops}
    if missing := expected - stacks.keys():
        raise Pending(f'COM4 capture lacks stack marks for {sorted(missing)}')
    require(all(stacks[name] > STACK_MIN for name in expected), f'DriveLink stack below gate: {stacks}')
    return stacks


def record_tick_runtime(capture, timestamp):
    index = capture['trigger_index']
    period = capture['period_us']
    require(index is not None and index + 1 < len(capture['rows']), 'capture missed the recorded tick')
    # The record is emitted in the trigger tick. Loop timing publishes after sampling.
    require(abs(timestamp - capture['trigger_timestamp_us']) < period, 'record and trigger tick did not align')
    return capture['rows'][index + 1]['typed_values'][0]


def compare_baseline(args, current, aux):
    directory = args.baseline
    if directory is None or not (directory / 'report.json').is_file():
        raise Pending('provide --baseline with the passing HELLO capture directory for this transport')
    report = read_json(directory / 'report.json')
    require((report['case'], report['verdict'], report['transport'], report['node']) ==
            ('hello', 'pass', args.transport, args.node), 'baseline case, transport or node mismatch')
    require(all(report['firmware'][key] == current['firmware'][key] for key in ('device_id', 'build_id')) and
            report['aux']['build_id'] == aux['build_id'], 'baseline must use the same boards and builds')
    require((directory / 'ticks.json').is_file(), 'baseline is missing its tick capture')
    return dict(report=str((directory / 'report.json').resolve()),
                worst_setup_tick_us=report['transition']['max_run_us'],
                record_minus_worst_setup_us=current['transition']['record_tick_us'] -
                report['transition']['max_run_us'])


@contextmanager
def saved_layout(cli, path, audit, temporary, device_id, extra_refs=(), pending_refs=()):
    if path.exists():
        raise RuntimeError(recovery_instruction(cli, path))
    info, original, refs, values = preflight(cli)
    require(info['device_id'] == device_id, f'expected board {device_id}, found {info["device_id"]}')
    require(not info['firmware_version'].endswith('-vdev'), 'hardware firmware required')
    require(cli('status')['arm_state'] == 0, 'start disarmed')
    capture = cli('capture-status')
    require(capture['state'] == 'idle' and not capture['configured'], 'start with no configured capture')
    extra = [ref for ref in extra_refs if ref not in refs]
    if extra:
        refs += extra
        values += cli('get', *extra)['typed_values']
    snapshot = dict(device_id=info['device_id'], instances=original, refs=refs, values=values, temporary=temporary)
    if pending_refs:
        snapshot['pending_refs'] = pending_refs
    save_recovery(path, snapshot)
    audit['original'] = snapshot
    audit['firmware'] = info
    try:
        yield info
    finally:
        failure = sys.exception()
        try:
            restore_layout(cli, snapshot)
        except BaseException as cleanup:
            audit['restored'] = False
            print(recovery_instruction(cli, path), file=sys.stderr, flush=True)
            if failure is None:
                raise
            failure.add_note(f'Cleanup also failed: {cleanup}. See {path.resolve()}.')
        else:
            path.unlink()
            audit['restored'] = True


def modules(transport, case):
    if case == 'closed-loop':
        return [(TRANSPORTS[transport][0], 'hil_bus'), (LINK, 'hil_node'), (AUX_PID, 'hil_closed')]
    result = [(TRANSPORTS[transport][0], 'hil_bus'), (LINK, 'hil_node'), (SERVO, 'hil_servo')]
    if transport == 'spi':
        result += [(MOTOR, 'hil_motor'), (ENCODER, 'hil_encoder'), (PID, 'hil_pid')]
    if case == 'peer':
        result += [(LINK, 'hil_absent')]
    return result


class Bench:
    def __init__(self, cli, args, report):
        self.cli, self.args, self.report = cli, args, report
        self.bus_type, self.rate, self.realtime, self.bus_config = TRANSPORTS[args.transport]
        if args.case == 'closed-loop' and args.transport == 'i2c':
            self.rate = 50
            self.bus_config = {**self.bus_config, 'clock_hz': 100_000}

    def configure(self, info):
        cli, args = self.cli, self.args
        loops = [loop['id'] for loop in info['loops'] if loop['realtime'] == self.realtime]
        require(loops, 'required loop missing')
        self.loop = loops[0]
        self.instances = {}
        for kind, label in modules(args.transport, args.case):
            self.instances[label] = (kind, cli('add', kind, label, self.loop)['instance'])
        bus = self.wire('hil_bus')
        node = self.wire('hil_node')
        park_mode = args.servo_mode == 'hold_park'
        # Pin 4 is reserved for the link on both board files and never driven as servo PWM.
        servo_pin = 4 if args.case == 'reject' else SERVO_PIN
        live_config = [f'5:{self.loop}:1={self.rate}', '0:0:4=1000']
        config = [*self.assign('hil_bus', **self.bus_config),
                  *self.assign('hil_node', bus=bus, node_id=args.node, timeout_ms=0)]
        if args.case == 'closed-loop':
            config += self.assign('hil_closed', node=node, pwm_pin=1, dir_pin=2, pin_a=6, pin_b=7,
                                  pwm_freq_hz=PWM_HZ, control_hz=500, telemetry=0)
        else:
            config += self.assign('hil_servo', node=node, pwm_pin=servo_pin, pwm_freq_hz=50,
                                  disarm_mode=int(park_mode), park_position=0)
        if args.case == 'peer':
            alternate = 0x29 if args.node == 0x28 else 0x28
            config += self.assign('hil_absent', bus=bus, node_id=alternate, timeout_ms=0)
        if args.transport == 'spi' and args.case != 'closed-loop':
            m = motor_settings(args.motor_settings)
            if args.case == 'ros':
                require(m['pos_kp'] > 0, 'the ROS position tracking check needs a commissioned pos_kp')
            config += self.assign('hil_motor', node=node, pwm_pin=1, dir_pin=2, pwm_freq_hz=PWM_HZ,
                                  duty_limit=DUTY_LIMIT)
            config += self.assign('hil_encoder', node=node, pin_a=6, pin_b=7,
                                  counts_per_rev=m['counts_per_rev'], gear_ratio=m['gear_ratio'])
            config += self.assign('hil_pid', actuator=self.wire('hil_motor'), feedback=self.wire('hil_encoder'),
                                  duty_limit=DUTY_LIMIT, velocity_limit=2,
                                  **{'vel.kp': m['vel_kp'], 'vel.ki': m['vel_ki'], 'pos.kp': m['pos_kp']})
        cli('set', *config)
        cli('set', *live_config)
        config += live_config
        if args.case == 'closed-loop':
            stack_settings = [f'5:{self.loop}:5={args.stack_bytes}', f'{STACK_LOG_PERIOD}=1']
            for setting in stack_settings:
                cli('set', setting)
            config += stack_settings
        refs = [item.split('=', 1)[0] for item in config]
        stored = cli('get-pending', *refs)['typed_values']
        after = cli.reboot()
        require(after['device_id'] == info['device_id'], 'unexpected board after reboot')
        require(cli('get', *refs)['typed_values'] == stored, 'HIL settings did not persist')
        states = {(item['type'], item['instance']): item['state'] for item in cli('instances')}
        require(all(states.get(ref) == 0 for ref in self.instances.values()), f'HIL instances failed: {states}')
        self.report.update(config=dict(zip(refs, stored, strict=True)), instances=self.instances)
        self.configure_telemetry()

    def configure_telemetry(self):
        telemetry = []
        if self.args.case == 'closed-loop':
            items = self.cli('items', self.instances['hil_closed'][0])
            self.closed_items = {item['name']: item['id'] for item in items}
            telemetry = [self.ref('hil_closed', self.closed_items[name])
                         for name in ('duty', 'waiting_for_command', 'params_pending', 'state_age_us')]
        self.cli('sub-config', 0, self.loop, max(1, self.rate // 20),
                 *(self.ref('hil_node', i) for i in range(256, 269)),
                 *telemetry,
                 *(f'5:{self.loop}:{i}' for i in range(256, 260)))

    def assign(self, label, **params):
        return assignments(self.cli, *self.instances[label], **params)

    def wire(self, label):
        return wiring(*self.instances[label])

    def ref(self, label, item):
        kind, instance = self.instances[label]
        return f'{kind}:{instance}:{item}'

    def link(self):
        fields = ('state', 'good_cycles', 'lost_cycles', 'reply_age_us', 'effective_timeout_ms',
                  'link_version', 'fw_version', 'build_id', 'mcu', 'transport', 'program',
                  'reset_count', 'last_refusal')
        values = self.cli('sub-stream', 0)['typed_values'][:len(fields)]
        return dict(zip(fields, values, strict=True))

    def cycle(self):
        def ready():
            state = self.link()
            return state if state['state'] == CYCLIC else None

        state = wait(ready, 'cyclic link', timeout=15)
        transport = 1 if self.args.transport == 'spi' else 2
        require(state['mcu'] == 1 and state['transport'] == transport and state['program'] == 0,
                f'unexpected aux HELLO: {state}')
        return state

    def diagnostics(self):
        return self.cli('diag-entries')

    def count(self, label, code):
        kind, instance = self.instances[label]
        return next((row['count'] for row in self.diagnostics()
                     if (row['source'], row['instance'], row['code']) == (kind, instance, code)), 0)

    def active(self, label, code):
        kind, instance = self.instances[label]
        return any((row['source'], row['instance'], row['code']) == (kind, instance, code)
                   and row['state'] & 2 for row in self.diagnostics())

    def loop_stats(self):
        return self.cli('sub-stream', 0)['typed_values'][-4:]

    def steady(self, cycles=CYCLE_COUNT, min_seconds=0):
        before = self.cycle()
        before_status = self.cli('status')
        start_loop = self.loop_stats()
        noncyclic = set()
        started = time.monotonic()

        def enough():
            state = self.link()
            if state['state'] != CYCLIC:
                noncyclic.add(state['state'])
            return state if (state['good_cycles'] - before['good_cycles'] >= cycles and
                             time.monotonic() - started >= min_seconds) else None

        after = wait(enough, f'{cycles:,} steady-state exchanges', timeout=cycles / self.rate + 20)
        end_loop = self.loop_stats()
        self.report['window'] = dict(before=before, after=after, before_status=before_status,
                                     after_status=self.cli('status'), start_loop=start_loop, end_loop=end_loop,
                                     noncyclic_states=sorted(noncyclic))
        self.report['window']['good_delta'] = after['good_cycles'] - before['good_cycles']
        self.report['window']['lost_delta'] = after['lost_cycles'] - before['lost_cycles']
        if self.args.case == 'closed-loop':
            self.report['after_steady_diagnostics'] = self.diagnostics()
        require(not noncyclic and not self.report['window']['lost_delta'],
                f'unexpected steady-state loss: {before} -> {after}')
        require(start_loop[1] == end_loop[1], 'overrun in the clean exchange window')

    def closed_loop(self, logs):
        cli = self.cli
        ready = self.ref('hil_closed', self.closed_items['params_ready'])
        require(cli('status')['arm_state'] == 0, 'the closed-loop smoke requires disarm')
        wait(lambda: cli('action', ready)['values'][0] == 1, 'initial gain acknowledgement', timeout=10)
        self.report['before_reconfigure'] = dict(link=self.link(), diagnostics=self.diagnostics())
        cli('set', *self.assign('hil_closed', telemetry=1, control_hz=1000, **{'vel.kp': 0.25}))
        wait(lambda: cli('action', ready)['values'][0] == 1, 'reconfiguration and live gains', timeout=20)
        self.cycle()
        sample = cli('sub-stream', 0)['typed_values'][13:17]
        self.report['closed_loop_state'] = dict(zip(('duty', 'waiting', 'params_pending', 'state_age_us'),
                                                   sample, strict=True))
        duty, waiting, pending, age = sample
        require(duty == 0 and waiting and not pending and age < 2_000_000,
                f'unexpected disarmed closed-loop state: {sample}')
        self.report['after_reconfigure'] = dict(link=self.link(), diagnostics=self.diagnostics())
        self.report['before_steady_diagnostics'] = self.diagnostics()
        start = logs['aux'].stat().st_size
        self.steady(min_seconds=12)  # The aux console emits timing about every five seconds.
        data = logs['aux'].read_bytes()[start:]
        # Exclude a partial line at either capture boundary.
        complete = data[data.find(b'\n') + 1:data.rfind(b'\n') + 1]
        timing = parse_console(complete.decode(errors='replace'))['control']
        if len(timing) < 2:
            raise Pending('COM5 capture lacks two complete control timing samples in the steady window')
        self.report['steady_control_timing'] = timing
        require(timing[-1]['ticks'] > timing[0]['ticks'], 'aux control ticks did not advance')
        require(all(row['missed'] == timing[0]['missed'] and row['timer_errors'] == timing[0]['timer_errors']
                    for row in timing), f'aux missed a control tick or timer programming failed: {timing}')
        require(cli('status')['arm_state'] == 0, 'the device did not stay disarmed')

    def capture(self, item):
        ref = self.ref('hil_node', item)
        trigger = ('threshold', ref, 'rising', CYCLIC) if item == 256 else ('value_change', ref)
        self.cli('capture-config', self.loop, 1, self.rate * 2, self.rate, *trigger,
                 f'5:{self.loop}:258', f'5:{self.loop}:256', f'5:{self.loop}:257',
                 self.ref('hil_node', 256), self.ref('hil_node', 267), self.ref('hil_node', 268))
        self.cli('capture-arm')

    def transition(self):
        case = self.args.case
        trigger = {'hello': 256, 'reset': 267, 'reject': 268}[case]
        self.capture(trigger)
        code = {'reset': 6, 'reject': 7}.get(case)
        events_path = self.args.out / 'events.ndjson'
        with event_stream(self.cli, events_path):
            if case == 'reset':
                checkpoint('Reset COM5 at its reset button while DriveLink is disarmed')
                checkpoint('After the aux has returned to cyclic, reset COM5 once more to test the record rate')
            else:
                checkpoint('Reconnect the active aux transport and start the wire capture')
            # Keep the watcher connected across HELLO, CONFIGURE and the capture tail.
            time.sleep(4)
        self.cli('capture-wait', 5000)
        capture = self.cli('capture-read')
        write_json(self.args.out / 'ticks.json', capture)
        require(not capture['irregular'], 'irregular device-side tick capture')
        rows = capture['rows']
        require(len(rows) >= self.rate and max(r['typed_values'][0] for r in rows[1:]) < 1_000_000 // self.rate,
                'transition trace exceeded its loop-period budget')
        require(rows[-1]['typed_values'][2] == rows[0]['typed_values'][2], 'overrun during transition trace')
        self.report['transition'] = dict(ticks='ticks.json', events='events.ndjson',
                                         max_run_us=max(r['typed_values'][0] for r in rows[1:]))
        if code is not None:
            events = read_events(events_path)
            instance = self.instances['hil_node'][1]
            chosen = [event for event in events if event.get('kind') == 1 and
                      (event.get('source'), event.get('instance'), event.get('code')) == (LINK, instance, code)]
            if not chosen:
                raise Pending('transition capture lacks the expected diagnostic record')
            require(all(b['timestamp_us'] - a['timestamp_us'] >= 1_000_000 for a, b in zip(chosen, chosen[1:])),
                    f'diagnostic rate cap exceeded: {chosen}')
            self.report['transition']['records'] = chosen
            dropped = self.count('hil_node', 8)
            self.report['transition']['records_dropped'] = dropped
            require(len(chosen) + dropped >= 2, 'record rate check needs at least two observed transitions')
            self.report['transition']['record_tick_us'] = record_tick_runtime(capture, chosen[0]['timestamp_us'])
            self.report['transition']['baseline'] = compare_baseline(self.args, self.report, self.link())
            if case == 'reset':
                require(all(r['arg0'] and r['arg1'] and r['arg0'] != r['arg1'] for r in chosen),
                        f'expected distinct old and new session ids: {chosen}')
                require(self.cycle()['reset_count'] >= 2, 'both aux resets must be counted')
            else:
                require(self.active('hil_servo', 4) and self.active('hil_node', LINK_DOWN),
                        'refused servo did not interlock ARM')
                require(self.link()['last_refusal'] in (0x202, 0x204), 'expected missing or reserved servo pin')
                require(all(r['arg0'] == self.wire('hil_servo') and r['arg1'] == self.link()['last_refusal']
                            for r in chosen), f'unexpected CONFIGURE refusal: {chosen}')
        else:
            self.cycle()

    def drive(self, refs, values, seconds):
        self.cli('cmd-config', 0, self.loop, *refs)
        self.cli('arm')
        self.cli('cmd-send', 0, 0, *values)
        return self.cli('keepalive', 0, 20, seconds * 50)

    def motor(self):
        cli = self.cli
        q = self.ref('hil_encoder', 258)
        cli('sub-config', 1, self.loop, 10, q)
        start = cli('sub-stream', 1)['typed_values'][0]
        checkpoint('Confirm the motor is unloaded, polarity probe is safe, and the cutoff is within reach')
        self.drive([self.ref('hil_pid', 514)], [.15], 1)
        end = cli('sub-stream', 1)['typed_values'][0]
        cli('disarm')
        require(end > start, f'encoder polarity probe failed: {start} -> {end}')
        cli('cmd-clear', 0)
        cli('set', *self.assign('hil_pid', mode=1))
        cli('sub-config', 1, self.loop, 10, self.ref('hil_encoder', 256), self.ref('hil_motor', 256))
        self.drive([self.ref('hil_pid', 512)], [1.0], 4)
        samples = watch_samples(cli, 'sub-stream', 1, 5)
        cli('disarm')
        velocities = [sample['typed_values'][0] for sample in samples]
        self.report['motor'] = dict(start_count=start, end_count=end, samples=samples, target_rad_s=1.0)
        require(abs(sum(velocities) / len(velocities) - 1.0) <= .3, f'velocity tracking: {velocities}')
        require(all(abs(s['typed_values'][1]) <= DUTY_LIMIT + 1e-5 for s in samples), 'duty cap exceeded')

    def arm_fault(self):
        case, cli = self.args.case, self.cli
        initial_stats = console_sample(self.args.aux_console, self.args.out / 'aux-before.log')
        self.report['aux_before'] = initial_stats
        checkpoint(f'Prepare to {FAULTS[case]}. Keep motor power off. Apply the cut on GO and keep it in place')
        refs, values = [self.ref('hil_servo', 512)], [.5]
        if self.args.transport == 'spi':
            refs.append(self.ref('hil_pid', 514))
            values.append(.15)
        cli('cmd-config', 0, self.loop, *refs)
        before = self.cycle()
        seq_before = self.count('hil_node', 13)
        cli('arm')
        cli('cmd-send', 0, 0, *values)
        print('GO: apply the prepared cut during the six-second command window', flush=True)
        cli('keepalive', 0, 20, 300)
        status = wait(self.fault_status, 'DriveLink fault')
        wait(lambda: not self.active('hil_node', LINK_LOST), 'LinkLost clear after disarm')
        wait(lambda: self.active('hil_node', LINK_DOWN), 'LinkDown while the cut remains')
        after = self.link()
        require(after['lost_cycles'] > before['lost_cycles'], 'expected lost cycles during cut')
        seq_after = self.count('hil_node', 13)
        if case == 'request-cut' and self.args.transport == 'spi':
            require(seq_after > seq_before, 'MOSI-only interruption did not produce sequence misses')
        cli('ack-fault')
        require(cli('arm', code=5)['detail'] == BLOCKS_ARM, 'ARM must remain interlocked with link down')
        self.report['cut'] = dict(before=before, after=after, status=status, seq_before=seq_before,
                                  seq_after=seq_after, diagnostics=self.diagnostics())
        tripped = console_sample(self.args.aux_console, self.args.out / 'aux-cut.log')
        self.report['aux_while_cut'] = tripped
        require(tripped['link'][-1]['trips'] > initial_stats['link'][-1]['trips'] and
                tripped['link'][-1]['latched'] == 1, 'aux watchdog trip/latch absent from COM5')
        checkpoint('Remove the cut and keep the motor supply off')
        self.report['recovered'] = self.cycle()
        require(cli('status')['arm_state'] == 0, 'link return must leave DriveLink disarmed')
        if case == 'watchdog' and self.args.transport == 'spi':
            checkpoint('Keep motor supply off and the waveform capture running for an explicit re-arm')
            cli('cmd-clear', 0)
            self.drive([self.ref('hil_pid', 514)], [.15], 2)
            cli('disarm')

    def fault_status(self):
        status = self.cli('status')
        return status if status['arm_state'] == STATUS_FAULT and status['last_disarm_reason'] == FAULT_REASON else None

    def servo(self):
        checkpoint('Start capture on aux GPIO8, with the servo load and motor supply disconnected')
        self.drive([self.ref('hil_servo', 512)], [.5], 3)
        self.cli('disarm')
        checkpoint('Save the 50 Hz command and the disarmed stop/park waveform')

    def reversal(self):
        ref = self.ref('hil_pid', 514)
        checkpoint('Start capture on PWM, DIR, EN and SPI. Prepare to suppress the cyclic zero command at reversal. '
                   'Keep motor supply off')
        self.cli('cmd-config', 0, self.loop, ref)
        self.cli('testgen-run', 0, 20, 12000, self.loop, ref, 'square', 0, .15, 1, 1, 8000, 1)
        checkpoint('Save the waveform including the lost zero command and subsequent nonzero reversal')

    def recovery(self):
        before = self.cycle()
        counters_before = self.i2c_counts()
        path = self.args.out / 'events.ndjson'
        with event_stream(self.cli, path):
            checkpoint(f'Start the wire capture, {FAULTS[self.args.case]}, then save the waveform')
        after = self.cycle()
        counters_after = self.i2c_counts()
        self.report['i2c'] = dict(before=before, after=after, counters_before=counters_before,
                                   counters_after=counters_after, events=path.name)
        if self.args.case == 'i2c-abort':
            require(counters_after['aborted'] > counters_before['aborted'] or
                    counters_after['timeouts'] > counters_before['timeouts'], 'no transfer abort or timeout recorded')
        else:
            require(counters_after['clears'] > counters_before['clears'], 'no bus clear recorded')
            require(counters_after['reopened'] > counters_before['reopened'], 'controller did not reopen')
            records = [r for r in read_events(path) if r.get('kind') == 1 and
                       (r.get('source'), r.get('instance'), r.get('code')) ==
                       (I2C, self.instances['hil_bus'][1], 4)]
            if not records:
                raise Pending('missing BusRecovered events for the I2C clear')
            low_mask = 2 if self.args.case == 'scl-held' else 1
            require(any(row['arg0'] & low_mask for row in records) and
                    any(row['arg1'] == 0 and row['error'] == 0 for row in records),
                    'missing BusRecovered record showing both lines released')
            self.report['i2c']['records'] = records
        require(not self.active('hil_bus', 3), 'BusFault stayed active after cyclic recovery')

    def i2c_counts(self):
        return {name: self.count('hil_bus', code) for name, code in
                (('aborted', 5), ('timeouts', 6), ('clears', 7), ('reopened', 8))}

    def peer(self):
        before = self.cycle()
        first = self.i2c_counts()
        start_loop = self.loop_stats()
        time.sleep(2)  # Several reply-decision windows and at least one reopen interval.
        after = self.cycle()
        last = self.i2c_counts()
        end_loop = self.loop_stats()
        self.report['peer'] = dict(before=before, after=after, counters_before=first, counters_after=last,
                                   start_loop=start_loop, end_loop=end_loop)
        require(last['aborted'] > first['aborted'] and last['reopened'] == first['reopened'],
                f'absent-peer deadline or healthy reply handling failed: {first} -> {last}')
        require(after['good_cycles'] > before['good_cycles'] and after['lost_cycles'] == before['lost_cycles'],
                'absent peer disturbed the healthy node')
        require(self.active('hil_absent', LINK_DOWN) and not self.active('hil_bus', 3),
                'expected only the absent node to be down')
        require(start_loop[1] == end_loop[1], 'absent peer caused a loop overrun during the reply window')
        malformed_before = self.count('hil_node', 10) + self.count('hil_node', 11)
        path = self.args.out / 'events.ndjson'
        with event_stream(self.cli, path):
            checkpoint('Capture one corrupted reply from the responding address during the absent-peer trial. '
                       'Keep the I2C transfer itself complete and allow the next healthy replies through')
            time.sleep(1)
        stable = self.cycle()
        malformed_after = self.count('hil_node', 10) + self.count('hil_node', 11)
        final = self.i2c_counts()
        self.report['peer'].update(after_corruption=stable, malformed_before=malformed_before,
                                   malformed_after=malformed_after, final_counters=final, events=path.name)
        require(malformed_after > malformed_before and stable['lost_cycles'] > after['lost_cycles'],
                'no malformed reply reached the reply-decision window')
        require(stable['good_cycles'] > after['good_cycles'] and final['reopened'] == last['reopened'],
                'healthy reply did not suppress controller re-creation')

    def remote(self):
        if self.args.case == 'ros':
            self.motor()
        checkpoint('Lend COM3 to WSL and run the documented agent or ROS case. '
                   f'Save its report to {self.args.out.resolve() / "remote.json"}, then return COM3 to Windows')
        info = self.cli.connect()
        require(info['device_id'] == self.report['firmware']['device_id'], 'wrong board after WSL handoff')
        require(self.cli('status')['arm_state'] == 0, 'remote teardown left DriveLink armed or faulted')
        self.configure_telemetry()
        self.cycle()
        path = self.args.out / 'remote.json'
        if not path.is_file():
            raise Pending(f'missing agent or ROS report: {path}')
        self.report['remote'] = validate_remote(read_json(path), self.args.case, info['device_id'])


def validate_remote(data, case, device_id):
    if case == 'ros':
        require(data.get('verdict') == 'PASS' and data.get('mock') is False and
                ['aux_joint', 'hil_pid'] in data.get('joints', []) and data.get('checks'),
                'expected a passing physical ROS command check for aux_joint=hil_pid')
    else:
        require(data.get('info', {}).get('device_id') == device_id, 'agent reported the wrong device')
        labels = {row['label'] for row in data.get('instances', [])}
        require({'hil_bus', 'hil_node', 'hil_servo'} <= labels, 'aux instances missing through the agent')
        require('ready_diagnostics' in data, 'agent did not record diagnostics after recovery')
        require(any(row['source'] == LINK and row['code'] == LINK_DOWN and row['state'] & 2
                    for row in data.get('cut_diagnostics', [])), 'agent did not observe LinkDown under cut')
        require(not any(row['source'] == LINK and row['code'] == LINK_DOWN and row['state'] & 2
                        for row in data.get('ready_diagnostics', [])), 'agent still reports LinkDown after recovery')
    return data


def waveform(args, report, template):
    """Check operator measurements and retain the instrument's raw export beside them."""
    path = args.out / 'wave.json'
    if not path.is_file() and template:
        write_json(args.out / 'wave-template.json', dict(case=args.case, transport=args.transport,
                                                         node=args.node, trace='', **dict.fromkeys(template)))
        checkpoint(f'Save the raw instrument export and fill {path.resolve()} from wave-template.json')
    if not path.is_file():
        raise Pending(f'missing waveform evidence: {path}')
    data = read_json(path)
    require([data.get(k) for k in ('case', 'transport', 'node')] == [args.case, args.transport, args.node],
            'waveform evidence belongs to another case or transport')
    raw = (args.out / data.get('trace', '')).resolve()
    require(raw.is_relative_to(args.out.resolve()) and raw != path.resolve(), 'raw trace must be inside this run')
    if not raw.is_file() or raw.stat().st_size == 0:
        raise Pending(f'missing raw instrument export: {raw}')
    for key in template:
        if data.get(key) is None:
            raise Pending(f'missing waveform measurement {key}')
    report['waveform'] = data
    return data


def measure_waveform(args, report):
    case = args.case

    def get(*keys):
        readings = waveform(args, report, keys)
        for key in keys:
            value = readings[key]
            require(type(value) in (int, float) and math.isfinite(value) and value >= 0, f'invalid {key}')
        return [readings[key] for key in keys]

    if case == 'hello':
        cyclic, packed, hello = get('cyclic_us', 'packed_us', 'hello_us')
        require(0 < cyclic < packed < 1_000_000 / TRANSPORTS[args.transport][1] and hello > 0,
                'invalid cyclic, packed or HELLO timing')
        budget = report['aux']['effective_timeout_ms']
        require(3_000 / TRANSPORTS[args.transport][1] + 5 + packed / 1000 <= budget + 1,
                f'measured packed exchange does not fit within automatic timeout {budget} ms')
    elif case == 'servo':
        hz, command, fallback = get('frequency_hz', 'command_us', 'fallback_us')
        require(abs(hz - 50) <= 1 and abs(command - (1500 + 500 / math.pi)) <= 5, 'servo command waveform mismatch')
        expected = 1500 if args.servo_mode == 'hold_park' else 0
        require(abs(fallback - expected) <= (5 if expected else 0), 'incorrect disarmed fallback waveform')
    elif case in ('link-loss', 'request-cut', 'watchdog'):
        keys = ['last_valid_to_fallback_us', 'fallback_us']
        if args.transport == 'spi':
            keys += ['pwm_off_us', 'enable_off_us', 'watchdog_flag_lag_exchanges']
        if case == 'watchdog' and args.transport == 'spi':
            keys += ['pre_rearm_motor_pulses', 'post_rearm_motor_pulses']
        wait_us, park, *spi = get(*keys)
        limit = report['cut']['before']['effective_timeout_ms'] * 1000
        expected = 1500 if args.servo_mode == 'hold_park' else 0
        require(0 < wait_us <= limit + 21_000 and abs(park - expected) <= (5 if expected else 0),
                'watchdog trip time or park pulse mismatch')
        if spi:
            off, enable, lag, *rearm = spi
            old = report['aux_before']['driver'][-1]['stale_reply']
            new = report['aux_stats']['driver'][-1]['stale_reply']
            require(0 < off <= limit + 1100 and 0 < enable <= limit + 1100 and lag in (0, 1) and 0 <= new - old <= 1,
                    'SPI watchdog did not remove effort or queued reply lag exceeded one exchange')
            if rearm:
                require(rearm[0] == 0 and rearm[1] > 0, 'motor released before explicit re-arm or failed to resume')
    elif case == 'reversal':
        zero, lost = get('zero_before_dir_us', 'lost_zero_commands')
        require(zero >= 1_000_000 / PWM_HZ and lost >= 1, 'reversal interval or lost zero command failed')
    elif case == 'peer':
        corrupted, healthy = get('corrupted_complete_replies', 'healthy_replies_before_deadline')
        require(corrupted >= 1 and healthy >= 1, 'no waveform evidence of malformed and then healthy replies')
    elif case in I2C_ONLY - {'peer'}:
        pulse, stop, recovery, longest = get('clear_pulses', 'stop_seen', 'release_to_cyclic_us', 'longest_attempt_us')
        limit = 30_000 if case == 'i2c-abort' else 1000
        require(pulse in range(10) and recovery > 0 and 0 < longest <= limit,
                'I2C clear or recovery outside bounds')
        if case == 'sda-release':
            require(pulse >= 1 and stop == 1, 'expected clear clocks and STOP when SDA releases')
        if case in ('sda-held', 'scl-held', 'i2c-abort'):
            require(stop == 0, 'unexpected clear STOP during the held-line or idle-line abort interval')
        if case in ('scl-held', 'i2c-abort'):
            require(pulse == 0, 'unexpected clear clocks during held SCL or idle-line abort')


def verify_wiring(args, report):
    # The original spike's pin commands are not present in normal firmware.
    # Reuse its one-wire-at-a-time, both-directions check with unpowered continuity.
    pins = '10 CS, 11 MOSI, 12 SCLK, 13 MISO, 4 SDA, 5 SCL, and GND'
    checkpoint(f'With boards unpowered, confirm end-to-end continuity in both directions and '
               f'no cross-shorts for {pins}. Confirm the verified fixture pin map and safe supply state')
    report['wiring_confirmed'] = pins


def run(args, report):
    cli = Device(args.cli, args.endpoint)
    if args.case == 'bare':
        info = cli.connect()
        require(info['device_id'] == args.device_id, 'wrong main devkit')
        report['firmware'] = info
        report['initial_status'] = cli('status')
        from serial.tools.list_ports import comports
        if args.main_console.casefold() not in {port.device.casefold() for port in comports()}:
            raise Pending(f'connect the main stack console at {args.main_console} before running the bare-board check')
        if not args.confirm_bare_board:
            checkpoint('Confirm COM3 GPIO4–5 and GPIO10–15 are disconnected and motor power is off')

        def stack_evidence(transport, loops):
            raw = capture_console(args.main_console, args.out / f'{transport}-main.log', 35)
            return parse_main_stacks(raw, loops)

        bare_board(cli, args.out / 'bare.json', args.recovery_file, observe_stacks=stack_evidence)
        report['bare'] = read_json(args.out / 'bare.json')
        report['restored'] = True
        return
    verify_wiring(args, report)
    if args.case in ('hello', 'reject'):
        checkpoint('Keep the active aux bus isolated until the capture is armed')
    closed = args.case == 'closed-loop'
    if closed:
        info = cli.connect()
        realtime = TRANSPORTS[args.transport][2]
        loops = [loop['id'] for loop in info['loops'] if loop['realtime'] == realtime]
        require(loops, 'required loop missing')
        stack_loop = loops[0]
        pending_refs = (f'5:{stack_loop}:5',)
        extra_refs = (*pending_refs, STACK_LOG_PERIOD)
    else:
        extra_refs = ()
        pending_refs = ()
    with saved_layout(cli, args.recovery_file, report, modules(args.transport, args.case), args.device_id,
                      extra_refs, pending_refs) as info:
        bench = Bench(cli, args, report)
        bench.configure(info)
        if args.case not in ('hello', 'reject'):
            report['aux'] = bench.cycle()
        report['initial_diagnostics'] = bench.diagnostics()
        action = {
            'steady': bench.steady, 'closed-loop': bench.closed_loop,
            'hello': bench.transition, 'reset': bench.transition, 'reject': bench.transition,
            'motor': bench.motor, 'servo': bench.servo, 'link-loss': bench.arm_fault, 'request-cut': bench.arm_fault,
            'watchdog': bench.arm_fault, 'reversal': bench.reversal, 'sda-held': bench.recovery,
            'sda-release': bench.recovery, 'scl-held': bench.recovery, 'i2c-abort': bench.recovery,
            'peer': bench.peer, 'agent': bench.remote, 'ros': bench.remote,
        }[args.case]
        if closed:
            with closed_loop_consoles(args) as logs:
                bench.closed_loop(logs)
            report['main_stack'] = dict(loop=bench.loop, configured_bytes=args.stack_bytes,
                                        minimum_free_bytes=parse_main_stacks(
                                            logs['main'].read_text(encoding='utf-8', errors='replace'),
                                            [f'core_loop_{bench.loop}']))
        else:
            action()
        report['final_diagnostics'] = bench.diagnostics()
        report['aux_final'] = bench.link()
        if args.case == 'hello':
            report['aux'] = report['aux_final']
        report['aux_stats'] = (parse_console(logs['aux'].read_text(encoding='utf-8', errors='replace')) if closed else
                               console_sample(args.aux_console, args.out / 'aux-console.log'))
        report['device_checks_complete'] = True
    measure_waveform(args, report)


def parse_args(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--cli', type=Path)
    parser.add_argument('--endpoint', default='serial://COM3')
    parser.add_argument('--device-id', default='1cdbd446ff38')
    parser.add_argument('--aux-console', default='COM5')
    parser.add_argument('--main-console', default='COM4')
    parser.add_argument('--stack-bytes', choices=(3072, 4096), type=int,
                        help='stack of the link.aux loop during the closed-loop case (default 4096)')
    parser.add_argument('--transport', choices=TRANSPORTS)
    parser.add_argument('--case', choices=CASES)
    parser.add_argument('--node', type=lambda text: int(text, 0))
    parser.add_argument('--servo-mode', choices=('hold_park', 'stop_pwm'), default='hold_park')
    parser.add_argument('--motor-settings', type=Path)
    parser.add_argument('--baseline', type=Path, help='passing HELLO run directory for reset or reject timing')
    parser.add_argument('--confirm-bare-board', action='store_true',
                        help='confirm GPIO4–5 and GPIO10–15 are disconnected and motor power is off')
    parser.add_argument('--out', type=Path, help='new directory for raw evidence and report.json')
    parser.add_argument('--recovery-file', type=Path, default=Path('build/aux-hil-recovery.json'))
    parser.add_argument('--restore', type=Path, help='restore the named board from a retained recovery snapshot')
    parser.add_argument('--review', type=Path, help='check newly added wave.json for a restored, pending run')
    args = parser.parse_args(argv)
    if args.review:
        if args.restore or args.case or args.transport or args.out or args.node is not None:
            parser.error('--review is a separate offline operation')
        return args
    if args.cli is None:
        parser.error('--cli is required for hardware operations')
    if not args.endpoint.startswith('serial://'):
        parser.error('a direct serial endpoint is required')
    if args.restore:
        if args.case or args.out or args.transport or args.node is not None:
            parser.error('--restore is a separate operation')
        return args
    if not args.case or not args.out:
        parser.error('--case and --out are required')
    if args.stack_bytes is not None and args.case != 'closed-loop':
        parser.error('--stack-bytes applies only to --case closed-loop')
    if args.case == 'closed-loop' and args.stack_bytes is None:
        args.stack_bytes = 4096
    if args.case == 'bare':
        if args.transport or args.node is not None:
            parser.error('the bare-board case runs both transports')
        return args
    if args.confirm_bare_board:
        parser.error('--confirm-bare-board applies only to --case bare')
    if args.transport is None:
        parser.error('--transport is required')
    if args.case in I2C_ONLY and args.transport != 'i2c' or args.case in SPI_ONLY and args.transport != 'spi':
        parser.error('case and transport do not match')
    if args.node is None:
        args.node = 0 if args.transport == 'spi' else 0x28
    if args.node not in ((0,) if args.transport == 'spi' else (0x28, 0x29)):
        parser.error('expected SPI slot 0 or I2C address 0x28/0x29')
    if args.case in MOTION and args.motor_settings is None:
        parser.error('supply the measured motor settings before commanding motion')
    if args.case in ('reset', 'reject') and args.baseline is None:
        parser.error('--baseline is required for reset or reject')
    return args


def main(argv=None):
    require(__debug__, 'run with Python assertions enabled for the existing bench helpers')
    args = parse_args(argv)
    if args.review:
        args.out = args.review
        path = args.out / 'report.json'
        report = read_json(path)
        require(report.get('verdict') == 'pending' and report.get('device_checks_complete') and
                report.get('restored') is True and (args.out / 'wave-template.json').is_file(),
                'offline review requires a completed, restored run pending its waveform')
        for key in ('case', 'transport', 'node', 'servo_mode'):
            setattr(args, key, report[key])
        try:
            measure_waveform(args, report)
        except Pending as exc:
            print(f'PENDING {args.case}: {exc}')
            return 2
        except Exception as exc:
            print(f'FAIL {args.case}: {exc}')
            return 1
        report['verdict'] = 'pass'
        report.pop('detail', None)
        write_json(path, report)
        print(f'PASS {args.case}: {path.resolve()}')
        return 0
    if args.restore:
        cli = Device(args.cli, args.endpoint)
        restore_layout(cli, read_json(args.restore), allow_safe_mode=True)
        args.restore.unlink()
        return 0
    args.out.mkdir(parents=True, exist_ok=False)
    report = dict(date=datetime.now(timezone.utc).isoformat(), transport=args.transport,
                  case=args.case, node=args.node, servo_mode=args.servo_mode, verdict='pending')
    path = args.out / 'report.json'
    write_json(path, report)
    try:
        run(args, report)
    except (Pending, KeyboardInterrupt) as exc:
        report['detail'] = str(exc) or 'interrupted'
        if report.get('restored') is False:
            report['verdict'] = 'fail'
    except Exception as exc:
        report.update(verdict='fail', detail=str(exc), notes=getattr(exc, '__notes__', []))
    else:
        report['verdict'] = 'pass'
    finally:
        write_json(path, report)
    print(f'{report["verdict"].upper()} {args.case}: {report.get("detail", "")} ({path.resolve()})')
    return {'pass': 0, 'fail': 1, 'pending': 2}[report['verdict']]


if __name__ == '__main__':
    sys.exit(main())
