#!/usr/bin/env python3
"""drivelink-agent end to end against virtual devices (Linux only, no hardware).

Starts three drivelink-vdev processes and one drivelink-agent that owns two of
them (aliases `base` and `arm`), then drives the shipped CLI and, where the CLI
cannot express a scenario, a minimal raw agent client written here.

  base  vdev with the default device id 02444c000001, owned by the agent
  arm   vdev with device id 02444c000002 (own state dir), owned by the agent
  ref   vdev with the same id/state shape as base, NOT owned by the agent: the
        reference for "through the agent equals directly". A vdev serves one
        TCP client at a time and the agent holds its devices' connection, so
        the agent's devices can never be queried directly while it runs.

Design notes (the reasons are repeated at the scenarios):
  * The CLI is one agent client per process and the agent clears a client's
    group slots when it disconnects. `sub-config` cannot outlive its process
    and `sub-stream` in a later process finds the group unconfigured, so the
    group scenario (5) uses raw clients that keep their connection open.
  * "Directly on vdev" checks for the agent's devices are therefore made
    after the agent has stopped (scenario 9), when vdev accepts a client again.
"""
import argparse
import collections
import json
import os
from pathlib import Path
import queue
import secrets
import select
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import time

sys.path.insert(0, str(Path(__file__).resolve().parents[3] / 'firmware/test/uart_comm'))
from protocol import CORE_PROTOCOL_VERSION, command_group_payload, crc8, crc16_ccitt, encode_frame

# Result / Detail values (protocol/defs/registry.yaml wire_enums).
R_OK, R_INVALID, R_NOT_FOUND, R_BUSY = 0, 1, 2, 5
R_NO_MEMORY = 4
D_CAPACITY, D_AGENT_VERSION, D_BAD_TOKEN, D_UNKNOWN_DEVICE, D_DEVICE_OFFLINE, D_LEASE_REQUIRED = 30, 54, 55, 56, 57, 58
D_UNSUPPORTED = 9
# Message types (docs/protocol/registry.md).
T_CORE_COMMAND, T_CORE_RESPONSE, T_AGENT_COMMAND, T_AGENT_RESPONSE, T_STATUS, T_SUB0 = 0x01, 0x41, 0x30, 0x70, 0x80, 0x81
AGENT_VERSION = 4
KIND_OTHER, KIND_GUI, KIND_CLI, KIND_ROS = 0, 1, 2, 3   # AgentClientKind
T_DISARM, T_DIAG_EVENT, T_AGENT_EVENT = 0x03, 0xC0, 0xF0
D_UNKNOWN_REF, D_WRONG_STATE = 1, 46
# Agent ops, events, lease reasons, history kinds (docs/protocol/agent.md).
OP_HELLO, OP_LIST_DEVICES, OP_LEASE_TAKE, OP_LEASE_RELEASE, OP_CLIENT_LIST, OP_TIME_PING = 1, 2, 3, 4, 5, 6
EV_CLOSING, EV_LEASE, EV_CLOCK, EV_HISTORY = 1, 2, 3, 4
L_TAKEN, L_RELEASED, L_DISCONNECTED = 1, 2, 3
H_DIAG, H_ARM, H_LEASE, H_ONLINE, H_OFFLINE = 1, 2, 3, 4, 5
ARM_DISARMED, ARM_ARMED = 0, 1
REASON_EXPLICIT, REASON_WATCHDOG = 1, 2
T_CMD0 = 0xA0
KIND_SUB, KIND_CMD = 0, 1   # LIST entry kinds
FAM_SYSTEM, OP_ARM, OP_DISARM = 1, 2, 3
FAM_GROUP, OP_SUB_CONFIG, OP_SUB_ENABLE, OP_SUB_CLEAR, OP_CMD_CONFIG, OP_CMD_CLEAR, OP_LIST = 5, 1, 2, 3, 4, 5, 6

BASE_ID, ARM_ID = '02444c000001', '02444c000002'
PROCS = []   # every child, for cleanup and for failure diagnostics
CLI = None
TOKEN = secrets.token_hex(12)
AGENT_URL = None


class Fail(Exception):
    pass


def fail(message, **context):
    raise Fail(message + ''.join(f'\n    {k} = {v!r}' for k, v in context.items()))


def expect(condition, message, **context):
    if not condition:
        fail(message + ''.join(f'\n    {k} = {v!r}' for k, v in context.items()))


class Proc:
    """A child process with its stdout/stderr collected by reader threads."""

    def __init__(self, name, argv):
        self.name, self.argv = name, argv
        self.lines, self.errors, self._q = [], [], queue.Queue()
        self.p = subprocess.Popen(argv, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, bufsize=1)
        self._threads = [threading.Thread(target=self._pump, args=(self.p.stdout, self.lines, True), daemon=True),
                         threading.Thread(target=self._pump, args=(self.p.stderr, self.errors, False), daemon=True)]
        for thread in self._threads:
            thread.start()
        PROCS.append(self)

    def _pump(self, stream, sink, to_queue):
        for line in stream:
            line = line.rstrip('\n')
            sink.append(line)
            if to_queue:
                self._q.put(line)

    def next_line(self, timeout, prefix=''):
        deadline = time.monotonic() + timeout
        while True:
            try:
                line = self._q.get(timeout=min(0.2, max(0.01, deadline - time.monotonic())))
                if line.startswith(prefix):
                    return line
            except queue.Empty:
                pass
            if self.p.poll() is not None and self._q.empty():
                fail(f'{self.name} exited ({self.p.returncode}) before printing {prefix!r}', **self.diag())
            if time.monotonic() >= deadline:
                fail(f'{self.name}: no {prefix!r} line within {timeout} s', **self.diag())

    def diag(self):
        return {f'{self.name} stdout': self.lines[-15:], f'{self.name} stderr': self.errors[-15:]}

    def alive(self):
        return self.p.poll() is None

    def kill(self):
        if self.p.poll() is None:
            self.p.kill()
        try:
            self.p.wait(timeout=10)
        except subprocess.TimeoutExpired:
            pass
        for thread in self._threads:
            thread.join(timeout=2)

    def terminate(self, timeout=10):
        if self.p.poll() is None:
            self.p.terminate()
        try:
            self.p.wait(timeout=timeout)
        except subprocess.TimeoutExpired:
            self.p.kill()
            self.p.wait(timeout=10)
            fail(f'{self.name} did not stop on SIGTERM within {timeout} s', **self.diag())
        return self.p.returncode


def start_vdev(name, vdev, state, port=0, device_id=None, extra=()):
    argv = [vdev, '--port', str(port), '--state', str(state), *extra]
    if device_id:
        argv += ['--device-id', device_id]
    proc = Proc(name, argv)
    line = proc.next_line(15, 'READY ')
    return proc, line[len('READY '):]


# ---------------------------------------------------------------- CLI helpers

def cli(endpoint, *command, device=None, token=None, env_token=None, code=0, timeout=20, lease=False,
        client_name=None):
    """Run the CLI with --json; return the envelope. Checks the exit code."""
    argv = [CLI, '--endpoint', endpoint]
    if device is not None:
        argv += ['--device', device]
    if token is not None:
        argv += ['--token', token]
    if client_name is not None:
        argv += ['--client-name', client_name]
    if lease:
        argv += ['--lease']
    argv += ['--json', *command]
    env = {k: v for k, v in os.environ.items() if k != 'DRIVELINK_AGENT_TOKEN'}
    if env_token is not None:
        env['DRIVELINK_AGENT_TOKEN'] = env_token
    try:
        run = subprocess.run(argv, capture_output=True, text=True, timeout=timeout, env=env)
    except subprocess.TimeoutExpired:
        fail(f'{command}: the CLI did not finish within {timeout} s')
    lines = run.stdout.strip().splitlines()
    expect(run.returncode == code, f'{command}: exit {run.returncode}, wanted {code}',
           stdout=run.stdout, stderr=run.stderr)
    expect(lines, f'{command}: empty stdout', stderr=run.stderr)
    try:
        envelope = json.loads(lines[-1])
    except ValueError:
        fail(f'{command}: stdout is not a JSON envelope', stdout=run.stdout, stderr=run.stderr)
    expect(envelope['ok'] == (code == 0), f'{command}: ok flag', envelope=envelope)
    return envelope


def add_actuator(url):
    """One actuator.mock (type 112, instance 0, loop 0) saved into the vdev, so the
    lease scenarios have a real commandable input (112:0:512, `duty`). Done on the
    directly reachable vdev, before the agent starts; base and ref get the same."""
    cli(url, 'add', '112', 'm0', '0')
    cli(url, 'save')
    cli(url, 'reboot')
    deadline = time.monotonic() + 15
    while True:
        try:
            if len(data(cli(url, 'instances'))) == 3:
                return
        except Fail:
            pass
        if time.monotonic() >= deadline:
            fail('the actuator instance did not appear after the reboot', url=url)
        time.sleep(0.3)


def direct_retry(endpoint, *command, seconds=8):
    """vdev serves one client and frees it only when it notices the close, so a
    first direct connection after the agent left may be refused: retry reads."""
    deadline = time.monotonic() + seconds
    while True:
        try:
            return cli(endpoint, *command)
        except Fail:
            if time.monotonic() >= deadline:
                raise
            time.sleep(0.2)


def via(device, *command, **kw):
    """The CLI through the agent."""
    return cli(AGENT_URL, *command, device=device, token=TOKEN, **kw)


def data(envelope):
    return envelope['data']


def agent_devices(**kw):
    return data(cli(AGENT_URL, 'agent-devices', token=TOKEN, **kw))['devices']


def wait_devices(predicate, description, timeout=30):
    deadline = time.monotonic() + timeout
    last = None
    while time.monotonic() < deadline:
        last = agent_devices()
        if predicate({d['alias']: d for d in last}):
            return {d['alias']: d for d in last}
        time.sleep(0.3)
    fail(f'timeout waiting for {description}', last_agent_devices=last)


# ------------------------------------------------------------ raw agent client

class RawClient:
    """A device connection speaking the agent protocol directly, so a group
    slot stays owned for as long as the test wants (a CLI process cannot)."""

    def __init__(self, name, device='base', rcvbuf=None, hello=True, kind=KIND_OTHER):
        """`device=''` makes a lobby connection; `hello=False` only connects."""
        self.name, self.seq = name, 0
        host, port = AGENT_URL[len('tcp://'):].rsplit(':', 1)
        self.kind = kind
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        if rcvbuf:
            self.sock.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, rcvbuf)   # before connect
        self.sock.settimeout(5)
        self.sock.connect((host, int(port)))
        self.buf = bytearray()
        self.frames = collections.defaultdict(lambda: collections.deque(maxlen=1000))
        self.eof, self.rx_bytes = False, 0
        self.order = []      # msg types of the first frames received, in arrival order
        if not hello:
            return
        self.send_hello(device=device)
        reply = self.take(T_AGENT_RESPONSE, 5)
        expect(reply[0] == AGENT_VERSION and reply[2] == 1, f'{name}: Hello reply header', reply=reply.hex())
        expect(reply[3] == R_OK, f'{name}: Hello refused', result=reply[3], detail=reply[4])
        self.client_id, kind = struct.unpack_from('<HB', reply, 5)
        expect(kind == (1 if device else 0), f'{name}: wrong connection kind', kind=kind)

    def send_hello(self, agent_version=AGENT_VERSION, core_version=CORE_PROTOCOL_VERSION, device='base', token=None):
        token = TOKEN if token is None else token
        body = bytes([core_version]) + b''.join(
            bytes([len(s)]) + s for s in (token.encode(), device.encode(), self.name.encode())) + bytes([self.kind])
        seq = self._next()
        self.send(T_AGENT_COMMAND, bytes([agent_version, seq, 1]) + body)
        return seq

    def agent_request(self, op, body=b'', timeout=5):
        seq = self._next()
        self.send(T_AGENT_COMMAND, bytes([AGENT_VERSION, seq, op]) + body)
        reply = self.take(T_AGENT_RESPONSE, timeout, lambda f: len(f) >= 5 and f[1] == seq)
        expect(reply[0] == AGENT_VERSION and reply[2] == op, f'{self.name}: agent response header', reply=reply.hex())
        return reply[3], reply[4], reply[5:]

    def wait_eof(self, timeout):
        """Read (keeping frames) until the agent closes; True if it did in time."""
        deadline = time.monotonic() + timeout
        while not self.eof and time.monotonic() < deadline:
            self.pump(min(0.1, max(0.0, deadline - time.monotonic())), eof_ok=True)
        return self.eof

    def _next(self):
        self.seq = self.seq % 250 + 1
        return self.seq

    def send(self, msg_type, payload):
        self.sock.sendall(encode_frame(msg_type, payload))

    def _extract(self):
        while True:
            at = self.buf.find(b'\xaa\xaa\xaa')
            if at < 0:
                del self.buf[:max(0, len(self.buf) - 2)]
                return
            del self.buf[:at]
            if len(self.buf) < 7:
                return
            head = bytes(self.buf[3:6])
            length = struct.unpack_from('<H', head, 1)[0]
            if crc8(head) != self.buf[6] or length > 1024:
                del self.buf[:1]
                continue
            total = 7 + length + 2
            if len(self.buf) < total:
                return
            body = bytes(self.buf[3:7 + length])
            if crc16_ccitt(body) != struct.unpack_from('<H', self.buf, 7 + length)[0]:
                del self.buf[:1]
                continue
            self.frames[head[0]].append(bytes(self.buf[7:7 + length]))
            if len(self.order) < 64:
                self.order.append(head[0])
            del self.buf[:total]

    def pump(self, seconds, eof_ok=False):
        deadline = time.monotonic() + seconds
        while True:
            left = deadline - time.monotonic()
            if self.eof:
                if not eof_ok:
                    fail(f'{self.name}: agent closed the connection')
                time.sleep(max(0.0, min(left, 0.05)))
                return
            ready, _, _ = select.select([self.sock], [], [], max(0.0, left))
            if ready:
                try:
                    chunk = self.sock.recv(65536)
                except (ConnectionResetError, ConnectionAbortedError):
                    chunk = b''
                if not chunk:
                    self.eof = True
                    if not eof_ok:
                        fail(f'{self.name}: agent closed the connection')
                    return
                self.rx_bytes += len(chunk)
                self.buf += chunk
                self._extract()
            if left <= 0:
                return

    def take(self, msg_type, timeout, match=None):
        deadline = time.monotonic() + timeout
        while True:
            queue_ = self.frames[msg_type]
            for frame in list(queue_):
                if match is None or match(frame):
                    queue_.remove(frame)
                    return frame
            if self.eof:
                fail(f'{self.name}: agent closed the connection before frame 0x{msg_type:02x}')
            if time.monotonic() >= deadline:
                fail(f'{self.name}: no frame 0x{msg_type:02x} within {timeout} s')
            self.pump(0.05, eof_ok=True)

    def request(self, family, op, body=b'', timeout=5):
        seq = self._next()
        self.send(T_CORE_COMMAND, bytes([CORE_PROTOCOL_VERSION, seq, family, op]) + body)
        reply = self.take(T_CORE_RESPONSE, timeout, lambda f: len(f) >= 6 and f[1] == seq)
        return reply[4], reply[5], reply[6:]

    def sub_config(self, group, loop, divider, refs):
        body = struct.pack('<BBHB', group, loop, divider, len(refs)) + b''.join(struct.pack('<BBH', *r) for r in refs)
        return self.request(FAM_GROUP, OP_SUB_CONFIG, body)

    def sub_clear(self, group):
        return self.request(FAM_GROUP, OP_SUB_CLEAR, bytes([group]))

    def list_groups(self):
        entries, start = [], 0
        while True:
            result, detail, body = self.request(FAM_GROUP, OP_LIST, struct.pack('<H', start))
            expect(result == R_OK, f'{self.name}: LIST refused', result=result, detail=detail)
            _total, nxt, count = struct.unpack_from('<HHB', body)
            offset = 5
            for _ in range(count):
                kind, group, flags, loop, epoch, divider, n = struct.unpack_from('<BBBBBHB', body, offset)
                offset += 8
                refs = [struct.unpack_from('<BBH', body, offset + 4 * i) for i in range(n)]
                offset += 4 * n
                entries.append(dict(kind=kind, group=group, flags=flags, loop=loop, epoch=epoch, divider=divider, refs=refs))
            if nxt == 0xFFFF:
                return entries
            start = nxt

    # -- agent events (0xF0): version | event | body
    def take_events(self, event, seconds=0.0):
        """Pump, then remove and return the bodies of agent events of one kind, in order."""
        if seconds:
            self.pump(seconds, eof_ok=True)
        queue_, kept, out = self.frames[T_AGENT_EVENT], [], []
        for frame in list(queue_):
            if len(frame) >= 2 and frame[1] == event:
                out.append(bytes(frame[2:]))
            else:
                kept.append(frame)
        queue_.clear()
        queue_.extend(kept)
        return out

    def wait_events(self, event, count, timeout=5):
        """Wait until `count` events of one kind queued, then take them all."""
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            self.pump(0.05, eof_ok=True)
            if sum(1 for f in self.frames[T_AGENT_EVENT] if len(f) >= 2 and f[1] == event) >= count:
                return self.take_events(event)
            if self.eof:
                break
        fail(f'{self.name}: wanted {count} agent event(s) of kind {event}', got=self.take_events(event))

    def lease_take(self):
        return self.agent_request(OP_LEASE_TAKE)

    def lease_release(self):
        return self.agent_request(OP_LEASE_RELEASE)

    def cmd_config(self, group, loop, refs):
        body = struct.pack('<BBB', group, loop, len(refs)) + b''.join(struct.pack('<BBH', *r) for r in refs)
        return self.request(FAM_GROUP, OP_CMD_CONFIG, body)

    def arm(self):
        return self.request(FAM_SYSTEM, OP_ARM)

    def keepalives(self, epoch, seconds, period=0.05, group=0):
        """Send prefix-only command frames for a while (also reads what arrives)."""
        end = time.monotonic() + seconds
        while time.monotonic() < end:
            self.counter = (getattr(self, 'counter', 0) + 1) & 0xFFFF
            self.send(T_CMD0 + group, command_group_payload(epoch, self.counter))
            self.pump(period)

    def status_frames(self, seconds):
        """[(arm_state, last_disarm_reason)] of the status frames received over `seconds`."""
        return [(f[12], f[-1]) for f in self.drain(T_STATUS, seconds)]

    def drain(self, msg_type, seconds):
        self.pump(seconds)
        frames = list(self.frames[msg_type])
        self.frames[msg_type].clear()
        return frames

    def close(self):
        try:
            self.sock.close()
        except OSError:
            pass


# ------------------------------------------------------------------ scenarios

def scenario_1_agent_devices(ctx):
    devices = wait_devices(lambda d: all(a in d and d[a]['online'] for a in ('base', 'arm')),
                           'base and arm to come online')
    expect(list(devices) == ['base', 'arm'], 'agent-devices lists devices in config order', devices=devices)
    for alias, device_id, url in (('base', BASE_ID, ctx['base_url']), ('arm', ARM_ID, ctx['arm_url'])):
        record = devices[alias]
        expect(record['device_id'] == device_id and record['endpoint'] == url and record['clients'] == 0
               and record['name'] == '', f'{alias} record', record=record)
    # Readable form: ALIAS online|offline ID NAME ENDPOINT clients=N
    run = subprocess.run([CLI, '--endpoint', AGENT_URL, '--token', TOKEN, 'agent-devices'],
                         capture_output=True, text=True, timeout=20)
    expect(run.returncode == 0, 'readable agent-devices', stdout=run.stdout, stderr=run.stderr)
    expect(run.stdout.splitlines() == [f'base online {BASE_ID} - {ctx["base_url"]} clients=0',
                                       f'arm online {ARM_ID} - {ctx["arm_url"]} clients=0'],
           'readable agent-devices lines', stdout=run.stdout)
    return 'agent-devices lists base and arm online with their ids (readable and --json)'


def scenario_2_access(ctx):
    bad = cli(AGENT_URL, 'info', device='base', token='0' * 24, code=5)
    expect(bad['detail'] == D_BAD_TOKEN and bad['result'] == R_INVALID, 'wrong token', envelope=bad)
    bad = cli(AGENT_URL, 'agent-devices', token='0' * 24, code=5)
    expect(bad['detail'] == D_BAD_TOKEN, 'wrong token in the lobby', envelope=bad)
    unknown = via('nope', 'info', code=5)
    expect(unknown['detail'] == D_UNKNOWN_DEVICE and unknown['result'] == R_NOT_FOUND, 'unknown device', envelope=unknown)
    for device_id, alias in ((BASE_ID, 'base'), (ARM_ID, 'arm')):
        info = data(via(device_id, 'info'))
        expect(info['device_id'] == device_id, f'info by device id for {alias}', info=info)
        expect(data(via(alias, 'info'))['device_id'] == device_id, f'info by alias {alias}')
    # --device needs a token (option, or DRIVELINK_AGENT_TOKEN when the option is absent).
    cli(AGENT_URL, 'info', device='base', code=2)
    expect(data(cli(AGENT_URL, 'info', device='base', env_token=TOKEN))['device_id'] == BASE_ID, 'token from environment')
    expect(data(cli(AGENT_URL, 'info', device='base', token=TOKEN, env_token='wrong'))['device_id'] == BASE_ID,
           '--token wins over the environment')
    # --device with a serial endpoint, and agent-devices with --device, are usage errors.
    cli('serial:///dev/null', 'info', device='base', token=TOKEN, code=2)
    cli(AGENT_URL, 'agent-devices', device='base', token=TOKEN, code=2)
    # Without --device the token is ignored: a direct vdev endpoint works with any token.
    cli(ctx['ref_url'], 'info', token='ignored')
    return 'wrong token (BadToken), unknown device, device by id/alias, token from environment, usage errors'


def scenario_3_same_as_direct(ctx):
    ref = ctx['ref_url']
    for command in (('info',), ('types',), ('instances',), ('get', '0:0:4')):
        through = data(via('base', *command))
        direct = data(cli(ref, *command))
        expect(through == direct, f'{command[0]} through the agent differs from direct', through=through, direct=direct)
    # A live param: watchdog_ms (0:0:4). Written through the agent, read back
    # through it, compared with the same write made directly on the reference.
    original = data(via('base', 'get', '0:0:4'))['typed_values']
    try:
        through = data(via('base', 'set', '0:0:4=300'))
        direct = data(cli(ref, 'set', '0:0:4=300'))
        expect(through == direct and through['typed_values'] == [300], 'set through the agent', through=through, direct=direct)
        expect(data(via('arm', 'get', '0:0:4'))['typed_values'] == original, 'a write to base must not reach arm')
        expect(data(via('base', 'get', '0:0:4'))['typed_values'] == [300], 'read back through the agent')
    finally:
        via('base', 'set', f'0:0:4={original[0]}')
        cli(ref, 'set', f'0:0:4={original[0]}')
    return 'info, types, instances, get and set through the agent equal a direct vdev'


def scenario_4_lease_required(ctx):
    # Nobody holds the lease: ARM, CMD_CONFIG and CMD_CLEAR are holder-only.
    refused = via('base', 'arm', code=5)
    expect(refused['detail'] == D_LEASE_REQUIRED and refused['result'] == R_BUSY, 'arm through the agent', envelope=refused)
    refused = via('base', 'cmd-config', '0', '0', code=5)
    expect(refused['detail'] == D_LEASE_REQUIRED, 'cmd-config through the agent', envelope=refused)
    refused = via('base', 'cmd-clear', '0', code=5)
    expect(refused['detail'] == D_LEASE_REQUIRED, 'cmd-clear through the agent', envelope=refused)
    # DISARM is forwarded from every client; two different processes.
    via('base', 'disarm')
    via('base', 'disarm')
    expect(data(via('base', 'status'))['arm_state'] == 0, 'device is not armed')
    return 'arm/cmd-config/cmd-clear refused with LeaseRequired without the lease; disarm works from two clients'


def scenario_5_groups(ctx):
    # Raw clients keep their connection, hence their slots. Isolation is shown by:
    #  - each client's LIST view holds only its own group 0, with its own refs
    #    (A: two signals on loop 0, B: one signal on loop 1: different frame
    #    sizes), and its channel reads 0x81 for both although the device slots
    #    differ;
    #  - each stream carries only its own frames: A's are 12+4*2 bytes with its
    #    epoch, B's 12+4*1 bytes with its epoch, none cross over;
    #  - filling the device's whole pool with clients, a further client is refused
    #    Capacity, and clearing one client's group frees exactly one slot;
    #  - the agent clears the groups of disconnected clients: the pool is free
    #    again afterwards, and scenario 9 reads the device itself after the
    #    agent stopped (vdev serves one client, and the agent holds it, so the
    #    device cannot be queried directly while the agent runs).
    slots = data(via('base', 'get', '0:0:18'))['typed_values'][0]
    expect(slots >= 3, 'the device needs at least 3 subscription groups', slots=slots)
    clients = []
    try:
        a, b = RawClient('test-a'), RawClient('test-b')
        clients += [a, b]
        expect(a.client_id != b.client_id, 'client ids are unique', a=a.client_id, b=b.client_id)
        a_refs = [(5, 0, 256), (5, 0, 257)]
        b_refs = [(5, 1, 256)]
        result_a, detail_a, body_a = a.sub_config(0, 0, 10, a_refs)
        result_b, detail_b, body_b = b.sub_config(0, 1, 1, b_refs)
        expect(result_a == R_OK and result_b == R_OK, 'both SUB_CONFIG on group 0 succeed',
               a=(result_a, detail_a), b=(result_b, detail_b))
        expect(body_a[1] == T_SUB0 and body_b[1] == T_SUB0, 'both clients see channel 0x81', a=body_a.hex(), b=body_b.hex())
        epoch_a, epoch_b = body_a[0], body_b[0]
        frames_a, frames_b = a.drain(T_SUB0, 1.0), b.drain(T_SUB0, 1.0)
        expect(len(frames_a) >= 5 and len(frames_b) >= 5, 'both clients receive their frames',
               a=len(frames_a), b=len(frames_b))
        expect(all(len(f) == 12 + 4 * 2 and f[1] == epoch_a for f in frames_a), "A got a frame that isn't its own",
               sizes=sorted({len(f) for f in frames_a}))
        expect(all(len(f) == 12 + 4 * 1 and f[1] == epoch_b for f in frames_b), "B got a frame that isn't its own",
               sizes=sorted({len(f) for f in frames_b}))
        for client, refs, loop, divider in ((a, a_refs, 0, 10), (b, b_refs, 1, 1)):
            view = [e for e in client.list_groups() if e['kind'] == 0]
            expect(len(view) == slots and [e['group'] for e in view] == list(range(slots)),
                   f'{client.name}: LIST shows its own ids 0..{slots - 1}', view=view)
            expect(view[0]['flags'] & 1 and view[0]['refs'] == refs and view[0]['loop'] == loop
                   and view[0]['divider'] == divider, f'{client.name}: group 0 holds its own configuration', group=view[0])
            expect(all(e['flags'] == 0 and e['loop'] == 0xFF and not e['refs'] for e in view[1:]),
                   f'{client.name}: LIST shows no other configured group', view=view)
        # Fill the pool: slots-2 more clients take the remaining device slots.
        for i in range(slots - 2):
            filler = RawClient(f'test-f{i}')
            clients.append(filler)
            result, detail, _ = filler.sub_config(0, 0, 10, [(5, 0, 256)])
            expect(result == R_OK, f'filler {i} takes a free device slot', result=result, detail=detail)
        extra = RawClient('test-extra')
        clients.append(extra)
        result, detail, _ = extra.sub_config(0, 0, 10, [(5, 0, 256)])
        expect((result, detail) == (R_INVALID, D_CAPACITY), 'pool exhausted: Capacity', result=result, detail=detail)
        base = wait_devices(lambda d: d['base']['clients'] == slots + 1, 'client count of base')['base']
        expect(base['clients'] == slots + 1, 'agent-devices counts the connections', base=base)
        # Clearing A's group frees its slot for the refused client; B is unaffected.
        result, _, _ = a.sub_clear(0)
        expect(result == R_OK, 'A clears its group')
        result, detail, _ = extra.sub_config(0, 0, 10, [(5, 0, 256)])
        expect(result == R_OK, 'the freed slot is handed to the waiting client', result=result, detail=detail)
        b.drain(T_SUB0, 0.3)
        expect(len(b.drain(T_SUB0, 0.5)) >= 3, 'B keeps streaming while others change theirs')
    finally:
        for client in clients:
            client.close()
    # All raw clients are gone: the agent clears their slots, so the pool is free again.
    wait_devices(lambda d: d['base']['clients'] == 0, 'clients of base to drop to 0', timeout=5)
    time.sleep(1.0)
    again = []
    try:
        for i in range(slots):
            client = RawClient(f'test-again{i}')
            again.append(client)
            result, detail, _ = client.sub_config(0, 0, 10, [(5, 0, 256)])
            expect(result == R_OK, f'slot {i} is free after the earlier clients left', result=result, detail=detail)
    finally:
        for client in again:
            client.close()
    wait_devices(lambda d: d['base']['clients'] == 0, 'clients of base to drop to 0', timeout=5)
    return f'two clients own their own group 0 ({slots} device slots), streams do not cross, pool exhaustion, slots freed'


def watch_pair(device, command, count):
    procs = [Proc(f'cli-{i}', [CLI, '--endpoint', AGENT_URL, '--device', device, '--token', TOKEN,
                              '--json', command, str(count)]) for i in range(2)]
    for proc in procs:
        try:
            deadline = time.monotonic() + 20
            while proc.alive() and time.monotonic() < deadline:
                time.sleep(0.05)
            expect(not proc.alive(), f'{command} {count} did not finish', **proc.diag())
            expect(proc.p.returncode == 0, f'{command} exit code {proc.p.returncode}', **proc.diag())
        finally:
            proc.kill()
    return [[json.loads(line) for line in proc.lines] for proc in procs]


def scenario_6_status_events(ctx):
    # `events` does not filter: after the Hello an agent client first gets its
    # History and ClockModel events (and ClockModel updates), so watch longer.
    for command, count in (('status', 3), ('events', 12)):
        for envelopes in watch_pair('base', command, count):
            expect(len(envelopes) == count and all(e['ok'] for e in envelopes), f'{command} {count} envelopes',
                   envelopes=envelopes)
            # `status` keeps only the status stream (msg_type 128); `events` must see it among the agent events.
            frames = [e['data']['msg_type'] for e in envelopes]
            expect(all(t == 128 for t in frames) if command == 'status' else 128 in frames,
                   f'{command}: status frames', msg_types=frames)
    return 'two clients each receive status frames through status and events'


def scenario_7_offline_and_back(ctx):
    ctx['arm'].kill()
    devices = wait_devices(lambda d: not d['arm']['online'], 'arm to go offline', timeout=10)
    expect(devices['base']['online'], 'base stays online', devices=devices)
    expect(data(via('base', 'info'))['device_id'] == BASE_ID, 'base still works')
    offline = via('arm', 'info', code=5)
    expect(offline['detail'] == D_DEVICE_OFFLINE and offline['result'] == R_BUSY, 'offline device is refused',
           envelope=offline)
    restart_arm(ctx)
    expect(data(via('arm', 'info'))['device_id'] == ARM_ID, 'info --device arm after the restart')
    return 'killing arm marks it offline (base unaffected); restarting it brings it back'


def scenario_8_client_sees_device_loss(ctx):
    watcher = Proc('cli-watch-arm', [CLI, '--endpoint', AGENT_URL, '--device', 'arm', '--token', TOKEN, '--json', 'status', '1000'])
    try:
        watcher.next_line(15, '{')                    # connected and streaming
        ctx['arm'].kill()
        started = time.monotonic()
        while watcher.alive() and time.monotonic() - started < 10:
            time.sleep(0.05)
        expect(not watcher.alive(), 'the watcher is still running 10 s after the device died', **watcher.diag())
        code = watcher.p.returncode
        expect(code in (3, 4), 'the watcher must fail with a connection (3) or timeout (4) error', exit_code=code,
               **watcher.diag())
    finally:
        watcher.kill()
    return f'a client of arm exits (code {code}) within {time.monotonic() - started:.1f} s of the device dying'


def restart_arm(ctx):
    """Start the arm vdev again on its old endpoint (scenarios 7 and 15)."""
    ctx['arm'], url = start_vdev('vdev-arm', ctx['vdev'], ctx['arm_state'], port=ctx['arm_port'], device_id=ARM_ID)
    expect(url == ctx['arm_url'], 'arm restarted on the same endpoint', url=url, wanted=ctx['arm_url'])
    wait_devices(lambda d: d['arm']['online'], 'arm to come back online', timeout=15)


def sub_pool(ctx):
    return data(via('base', 'get', '0:0:18'))['typed_values'][0]


def core_header(frame):
    """(version, seq, family, op, result, detail) of a six-byte core response."""
    expect(len(frame) == 6, 'core response is six bytes', frame=frame.hex())
    return tuple(frame)


def scenario_10_hello_edge_cases(ctx):
    # (a) a first frame that is not agent_command: closed, nothing said.
    c = RawClient('t10a', hello=False)
    try:
        c.send(T_CORE_COMMAND, bytes([CORE_PROTOCOL_VERSION, 1, 1, 1]))
        expect(c.wait_eof(2), 'a core first frame must close the connection within 2 s')
        expect(c.rx_bytes == 0, 'a core first frame must get no reply', received=c.rx_bytes, buf=bytes(c.buf).hex())
    finally:
        c.close()
    # (b, e) agent version 1 / core version 9 in the Hello: the AgentVersion refusal
    # (the agent's own versions 2 and 10, response version byte 2), then close.
    for what, kwargs in (('agent version 1', dict(agent_version=1)), ('core version 9', dict(core_version=9))):
        c = RawClient('t10b', hello=False)
        try:
            seq = c.send_hello(**kwargs)
            reply = c.take(T_AGENT_RESPONSE, 3)
            wanted = bytes([AGENT_VERSION, seq, 1, R_INVALID, D_AGENT_VERSION, AGENT_VERSION, CORE_PROTOCOL_VERSION])
            expect(reply == wanted, f'{what}: AgentVersion refusal', reply=reply.hex(), wanted=wanted.hex())
            expect(c.wait_eof(2), f'{what}: the agent must close after the refusal')
        finally:
            c.close()
    # (c) a second Hello is WrongState and changes nothing; ListDevices still works.
    for device in ('', 'base'):
        c = RawClient('t10c', device)
        try:
            seq = c.send_hello(device=device)
            reply = c.take(T_AGENT_RESPONSE, 3, lambda f: f[1] == seq)
            expect(list(reply) == [AGENT_VERSION, seq, 1, R_INVALID, D_WRONG_STATE],
                   f'second Hello on a {"device" if device else "lobby"} connection', reply=reply.hex())
            result, detail, body = c.agent_request(2)
            expect(result == R_OK and detail == 0 and body[0] == 2, 'ListDevices after a refused second Hello',
                   result=result, detail=detail, body=body.hex())
            expect(not c.eof, 'the connection stays open')
        finally:
            c.close()
    # (d) no Hello at all, and bytes that never form a frame: closed by the hello timeout
    # (the agent runs with --hello-timeout-ms 500), nothing said.
    for what, junk in (('silence', b''), ('bytes that never form a frame', b'not a frame at all, just some bytes')):
        c = RawClient('t10d', hello=False)
        try:
            started = time.monotonic()
            if junk:
                c.sock.sendall(junk)
            expect(c.wait_eof(3), f'{what}: closed within the hello timeout')
            took = time.monotonic() - started
            expect(took < 2.5 and c.rx_bytes == 0, f'{what}: prompt close without a reply', seconds=took, received=c.rx_bytes)
        finally:
            c.close()
    return 'first frame not a Hello closes silently; AgentVersion refusal (agent v1, core v9) then close; second Hello WrongState; hello timeout'


def scenario_11_disarm_paths(ctx):
    c = RawClient('t11')
    try:
        v = CORE_PROTOCOL_VERSION

        def fast(header_tail, body=b''):
            seq = c._next()
            c.send(T_DISARM, bytes([v, seq]) + header_tail + body)
            return seq, c.take(T_CORE_RESPONSE, 5)

        seq, reply = fast(bytes([FAM_SYSTEM, OP_DISARM]))
        expect(core_header(reply) == (v, seq, FAM_SYSTEM, OP_DISARM, R_OK, 0), 'fast DISARM', reply=reply.hex(), seq=seq)
        seq, reply = fast(bytes([FAM_SYSTEM, OP_ARM]))
        expect(core_header(reply) == (v, seq, 0xFF, 0xFF, R_INVALID, 0), 'fast path with another op (ARM)',
               reply=reply.hex(), seq=seq)
        seq, reply = fast(bytes([FAM_SYSTEM, OP_DISARM]), b'\x00')
        expect(core_header(reply) == (v, seq, FAM_SYSTEM, OP_DISARM, R_INVALID, 0), 'fast DISARM with a body byte',
               reply=reply.hex(), seq=seq)
        result, detail, body = c.request(FAM_SYSTEM, OP_DISARM)
        expect((result, detail, body) == (R_OK, 0, b''), 'system DISARM as a core_command', got=(result, detail, body.hex()))
        # A wrong core version is answered by the agent as a device would.
        seq = c._next()
        c.send(T_CORE_COMMAND, bytes([9, seq, FAM_SYSTEM, 1]))
        reply = c.take(T_CORE_RESPONSE, 5)
        # (A device cannot parse a request of another version, so its reply carries seq 0.)
        expect(core_header(reply) in ((v, seq, 0xFF, 0xFF, R_INVALID, 0), (v, 0, 0xFF, 0xFF, R_INVALID, 0)),
               'core_command with version byte 9', reply=reply.hex(), seq=seq)
        expect(c.request(FAM_SYSTEM, OP_DISARM)[0] == R_OK, 'the connection is still usable')
    finally:
        c.close()
    return 'fast DISARM, wrong-op, body byte, system DISARM and a version-9 core_command answered as a device would'


def scenario_12_lease_rule_raw(ctx):
    c = RawClient('t12')
    try:
        # Without the lease, command-group streams (0xA0..0xBF) are dropped: no reply, no close.
        c.send(0xA0, command_group_payload(0, 0))
        c.send(0xA0, command_group_payload(1, 7))
        c.send(0xA5, command_group_payload(0, 0))
        c.send(0xBF, command_group_payload(0, 0))
        expect(not c.drain(T_CORE_RESPONSE, 0.5) and not c.drain(T_AGENT_RESPONSE, 0.1), 'command-group frames got a reply')
        result, detail, _ = c.request(FAM_GROUP, OP_CMD_CLEAR, bytes([0]))
        expect((result, detail) == (R_BUSY, D_LEASE_REQUIRED), 'cmd-clear over the raw link', got=(result, detail))
        result, detail, _ = c.cmd_config(0, 0, [ctx['cmd_ref']])
        expect((result, detail) == (R_BUSY, D_LEASE_REQUIRED), 'CMD_CONFIG over the raw link', got=(result, detail))
        result, detail, _ = c.arm()
        expect((result, detail) == (R_BUSY, D_LEASE_REQUIRED), 'ARM over the raw link', got=(result, detail))
        expect(c.request(FAM_SYSTEM, OP_DISARM)[0] == R_OK, 'DISARM from a non-holder still works')
        expect(c.request(FAM_SYSTEM, OP_DISARM)[0] == R_OK, 'the connection is still usable')
    finally:
        c.close()
    return 'without the lease: command frames dropped silently; CMD_CONFIG, cmd-clear and ARM refused with LeaseRequired; DISARM works'


def scenario_13_unmapped_groups(ctx):
    slots = sub_pool(ctx)
    expect(slots > 3, 'this scenario needs more than 3 subscription groups', slots=slots)
    c = RawClient('t13')
    try:
        result, detail, _ = c.request(FAM_GROUP, OP_SUB_ENABLE, bytes([3, 1]))
        expect((result, detail) == (R_INVALID, D_UNKNOWN_REF), 'SUB_ENABLE on an id without a slot', got=(result, detail))
        result, detail, body = c.sub_clear(3)
        expect((result, detail, body) == (R_OK, 0, bytes([0, 0x84])), 'SUB_CLEAR on an id without a slot',
               got=(result, detail, body.hex()))
        for group in (slots, 255):
            result, detail, _ = c.sub_config(group, 0, 10, [(5, 0, 256)])
            expect((result, detail) == (R_INVALID, D_CAPACITY), f'SUB_CONFIG with id {group} >= pool size {slots}',
                   got=(result, detail))
        view = [e for e in c.list_groups() if e['kind'] == 0]
        expect(not any(e['flags'] for e in view), 'nothing got configured', view=view)
    finally:
        c.close()
    return f'unmapped ids: ENABLE UnknownRef, CLEAR Ok [epoch 0, 0x84], CONFIG beyond the pool of {slots} Capacity'


def scenario_14_device_reboot(ctx):
    # vdev's reboot closes its TCP link after the reply (host/vdev/README.md; only its PTY
    # survives a reboot), so the agent sees the link fail rather than a Boot event, which
    # vdev emits into the rebuilt core with no client attached. What can be shown: the
    # device connection gets Closing (DeviceOffline) and then EOF, its group stream ends,
    # the device comes back, and a fresh client's group works with LIST showing only it.
    # A diag Boot (0xC0, kind 4) is accepted if one does arrive.
    refs = [(5, 0, 256), (5, 0, 257)]
    a = RawClient('t14a')
    try:
        result, detail, _ = a.sub_config(0, 0, 10, refs)
        expect(result == R_OK, 'group 0 before the reboot', result=result, detail=detail)
        expect(len(a.drain(T_SUB0, 0.6)) >= 3, 'frames flow before the reboot')
        via('base', 'reboot')
        expect(a.wait_eof(10), 'the connection must close when the device reboots')
        closing = [bytes(f) for f in a.frames[T_AGENT_EVENT]]
        expect(bytes([AGENT_VERSION, EV_CLOSING, 1]) in closing, 'Closing(DeviceOffline) before EOF',
               events=[f.hex() for f in closing])
        boot = [bytes(f) for f in a.frames[T_DIAG_EVENT] if len(f) > 3 and f[3] == 4]
    finally:
        a.close()
    wait_devices(lambda d: d['base']['online'], 'base to come back after the reboot', timeout=20)
    deadline = time.monotonic() + 15
    while True:
        try:
            expect(data(via('base', 'info'))['device_id'] == BASE_ID, 'info after the reboot')
            break
        except Fail:
            if time.monotonic() >= deadline:
                raise
            time.sleep(0.3)
    b = RawClient('t14b')
    try:
        result, detail, _ = b.sub_config(0, 0, 10, refs)
        expect(result == R_OK, 'a fresh SUB_CONFIG after the reboot', result=result, detail=detail)
        expect(len(b.drain(T_SUB0, 1.0)) >= 5, 'frames flow again after the reboot')
        view = [e for e in b.list_groups() if e['kind'] == 0]
        expect(view[0]['flags'] & 1 and view[0]['refs'] == refs and not any(e['flags'] for e in view[1:]),
               'LIST shows only the new group', view=view)
    finally:
        b.close()
    wait_devices(lambda d: d['base']['clients'] == 0, 'clients of base to drop to 0', timeout=5)
    return ('reboot: Closing(DeviceOffline) + EOF, stream stopped, device back, new group streams, LIST shows only it'
            + (' (a diag Boot arrived too)' if boot else ' (vdev drops TCP, so no diag Boot reaches the client)'))


def scenario_15_closing_events(ctx):
    if not ctx['arm'].alive():     # scenario 8 left it dead
        restart_arm(ctx)
    r = RawClient('t15', 'arm')
    try:
        ctx['arm'].kill()
        expect(r.wait_eof(10), 'the connection to a dead device must close')
        closing = r.take_events(EV_CLOSING)
        expect(closing == [bytes([1])], 'Closing(DeviceOffline) before EOF', events=[f.hex() for f in closing])
    finally:
        r.close()
    restart_arm(ctx)
    return 'a raw client of arm gets agent_event [2, 1, 1] (Closing, DeviceOffline) before EOF when the device dies'


def scenario_16_slow_client(ctx):
    # A client that subscribes to a fast group and never reads while flooding LIST requests
    # (small SO_RCVBUF so the agent's side fills quickly). The agent must keep serving
    # everyone else; it may close the slow client or keep it, either is accepted.
    started = time.monotonic()
    refs = [(5, 0, 256), (5, 0, 257)] * 4
    slow = RawClient('t16-slow', rcvbuf=4096)
    try:
        result, detail, _ = slow.sub_config(0, 0, 1, refs)
        if result != R_OK:
            refs = refs[:2]
            result, detail, _ = slow.sub_config(0, 0, 1, refs)
        expect(result == R_OK, 'the slow client subscribes', result=result, detail=detail)
        slow.sock.setblocking(False)
        pending, queued, closed_during = b'', 0, False
        last_check, checks = time.monotonic(), 0
        while time.monotonic() - started < 8 and not closed_during:
            if len(pending) < 4096:
                for _ in range(100):
                    seq = slow._next()
                    pending += encode_frame(T_CORE_COMMAND, bytes([CORE_PROTOCOL_VERSION, seq, FAM_GROUP, OP_LIST, 0, 0]))
                    queued += 1
            _, writable, _ = select.select([], [slow.sock], [], 0.02)
            if writable:
                try:
                    pending = pending[slow.sock.send(pending):]
                except BlockingIOError:
                    pass
                except OSError:
                    closed_during = True
            if time.monotonic() - last_check >= 2:
                expect(data(via('base', 'info', timeout=10))['device_id'] == BASE_ID, 'info while a client is stuck')
                expect(len(agent_devices()) == 2, 'agent-devices while a client is stuck')
                checks += 1
                last_check = time.monotonic()
        expect(queued >= 2000 or closed_during, 'enough LIST requests were sent', queued=queued)
        expect(checks >= 2 or closed_during, 'the agent was probed while flooded', checks=checks)
        # Read what the agent kept for it, until it closes or 3 s pass.
        read_until = time.monotonic() + 3
        while time.monotonic() < read_until and not slow.eof:
            ready, _, _ = select.select([slow.sock], [], [], 0.1)
            if ready:
                try:
                    chunk = slow.sock.recv(65536)
                except BlockingIOError:
                    continue
                except OSError:
                    chunk = b''
                if not chunk:
                    slow.eof = True
        outcome = 'closed by the agent' if (slow.eof or closed_during) else 'kept'
        expect(data(via('base', 'info', timeout=10))['device_id'] == BASE_ID, 'info after the flood')
        expect(len(agent_devices()) == 2, 'agent-devices after the flood')
    finally:
        slow.close()
    wait_devices(lambda d: d['base']['clients'] == 0, 'clients of base to drop to 0', timeout=10)
    time.sleep(0.5)
    again = RawClient('t16-again')
    try:
        result, detail, _ = again.sub_config(0, 0, 10, [(5, 0, 256)])
        expect(result == R_OK, 'the stuck client leaked no slot', result=result, detail=detail)
    finally:
        again.close()
    return (f'{queued} LISTs flooded by a client that never reads; agent stayed responsive ({checks} checks); '
            f'slow client {outcome}')


# ----------------------------------------------------------- lease scenarios

def parse_lease(body):
    """(holder_id, holder_name, previous_id, reason) of a Lease event body."""
    holder, = struct.unpack_from('<H', body)
    n = body[2]
    name = body[3:3 + n].decode()
    previous, = struct.unpack_from('<H', body, 4 + n)
    expect(len(body) == 7 + n, 'Lease event length', body=body.hex())
    return holder, name, previous, body[6 + n]


def lease_kind(body):
    """holder_kind (AgentClientKind) of a Lease event body."""
    return body[3 + body[2]]


def leases(c, count, timeout=5):
    return [parse_lease(b) for b in c.wait_events(EV_LEASE, count, timeout)]


def disarmed_with(c, reason, seconds=0.6):
    """Status frames over `seconds` end disarmed with the given last_disarm_reason."""
    frames = c.status_frames(seconds)
    expect(frames and frames[-1] == (ARM_DISARMED, reason), 'the device ends disarmed with the wanted reason',
           wanted=reason, last_frames=frames[-5:])


def settle(ctx, device='base', timeout=10):
    """No clients, no holder: the previous scenario's handoffs are complete."""
    wait_devices(lambda d: d[device]['clients'] == 0 and d[device]['holder_id'] == 0,
                 f'{device} to have no clients or holder', timeout=timeout)


def arm_holder(ctx, name, device='base'):
    """A raw client that takes the lease, configures command group 0 on the
    scenario's input, and arms with keepalives running. Returns (client, epoch)."""
    c = RawClient(name, device)
    result, detail, _ = c.lease_take()
    expect(result == R_OK, f'{name}: LeaseTake', result=result, detail=detail)
    leases(c, 1)
    return c, config_and_arm(ctx, c)


def config_and_arm(ctx, c):
    result, detail, body = c.cmd_config(0, 0, [ctx['cmd_ref']])
    expect(result == R_OK and body[1] == T_CMD0, f'{c.name}: CMD_CONFIG', result=result, detail=detail, body=body.hex())
    epoch = body[0]
    c.keepalives(epoch, 0.15)
    result, detail, _ = c.arm()
    expect(result == R_OK, f'{c.name}: ARM', result=result, detail=detail)
    c.keepalives(epoch, 0.3)
    return epoch


def scenario_A_take_and_arm(ctx):
    ref = ctx['cmd_ref']
    a, b = RawClient('lease-a'), RawClient('lease-b')
    try:
        result, detail, _ = a.lease_take()
        expect((result, detail) == (R_OK, 0), 'A LeaseTake', got=(result, detail))
        for c in (a, b):
            events = leases(c, 1)
            expect(events == [(a.client_id, 'lease-a', 0, L_TAKEN)], f'{c.name}: Lease event', events=events)
        devices = wait_devices(lambda d: d['base']['holder_id'] == a.client_id, 'the holder in ListDevices')
        expect(devices['base']['holder_name'] == 'lease-a' and devices['arm']['holder_id'] == 0, 'ListDevices holder',
               devices=devices)
        result, detail, body = a.cmd_config(0, 0, [ref])
        expect((result, detail) == (R_OK, 0) and len(body) == 2 and body[1] == T_CMD0, 'A CMD_CONFIG', got=body.hex())
        epoch = body[0]
        view = [e for e in a.list_groups() if e['kind'] == KIND_CMD]
        expect(view and view[0]['flags'] & 1 and view[0]['refs'] == [ref], 'A LIST shows its command group', view=view)
        view = [e for e in b.list_groups() if e['kind'] == KIND_CMD]
        expect(not any(e['flags'] for e in view), "B's LIST shows no command group", view=view)
        a.keepalives(epoch, 0.15)
        a.drain(T_STATUS, 0)
        result, detail, _ = a.arm()
        expect((result, detail) == (R_OK, 0), 'A ARM', got=(result, detail))
        a.keepalives(epoch, 0.9)
        frames = a.status_frames(0)
        states = [f[0] for f in frames]
        first = states.index(ARM_ARMED) if ARM_ARMED in states else None
        expect(first is not None and all(x == ARM_ARMED for x in states[first:]) and len(states) - first >= 3,
               'the status stream shows Armed through 0.9 s of keepalives (watchdog 200 ms)', frames=frames[-12:])
    finally:
        a.close()
        b.close()
    settle(ctx)
    return 'A takes the lease (A and observer B get the Lease event), configures a command group, arms and stays armed on keepalives'


def scenario_B_take_preempts(ctx):
    a, epoch_a = arm_holder(ctx, 'pre-a')
    b = RawClient('pre-b')
    try:
        b.drain(T_STATUS, 0)
        result, detail, _ = b.lease_take()
        expect((result, detail) == (R_OK, 0), 'B LeaseTake preempts', got=(result, detail))
        events = leases(a, 2)
        expect(events == [(0, '', a.client_id, L_TAKEN), (b.client_id, 'pre-b', 0, L_TAKEN)],
               'A sees the revocation then the grant', events=events)
        disarmed_with(b, REASON_EXPLICIT)
        view = [e for e in b.list_groups() if e['kind'] == KIND_CMD]
        expect(not any(e['flags'] for e in view), "A's command group was cleared: B's LIST shows none", view=view)
        result, detail, body = b.cmd_config(0, 0, [ctx['cmd_ref']])
        expect((result, detail) == (R_OK, 0), "B CMD_CONFIG on A's input (A's group is gone, else AlreadyBound)",
               got=(result, detail))
        result, detail, _ = a.arm()
        expect((result, detail) == (R_BUSY, D_LEASE_REQUIRED), 'A ARM after losing the lease', got=(result, detail))
        epoch = body[0]
        b.keepalives(epoch, 0.15)
        result, detail, _ = b.arm()
        expect((result, detail) == (R_OK, 0), 'B ARM', got=(result, detail))
        b.drain(T_STATUS, 0)
        b.keepalives(epoch, 0.6)
        frames = b.status_frames(0)
        expect(frames and frames[-1][0] == ARM_ARMED, 'B stays armed on keepalives', frames=frames[-5:])
    finally:
        a.close()
        b.close()
    settle(ctx)
    return 'B preempts armed A: A sees revoke+grant, device disarmed (Explicit), A group cleared, A ARM refused, B arms'


def scenario_C_holder_disconnect(ctx):
    a = RawClient('disc-a')
    b, epoch = arm_holder(ctx, 'disc-b')
    try:
        a.drain(T_STATUS, 0)
        a.take_events(EV_LEASE)
        b.close()
        events = leases(a, 1)
        expect(events == [(0, '', b.client_id, L_DISCONNECTED)], 'A sees Lease Disconnected', events=events)
        disarmed_with(a, REASON_EXPLICIT, 1.0)
    finally:
        a.close()
        b.close()
    settle(ctx)
    return 'armed holder disconnects: observer gets Lease Disconnected; device disarmed with Explicit, not Watchdog'


def scenario_D_release(ctx):
    a = RawClient('rel-a')
    try:
        expect(a.lease_take()[:2] == (R_OK, 0), 'LeaseTake')
        leases(a, 1)
        result, detail, _ = a.lease_release()
        expect((result, detail) == (R_OK, 0), 'LeaseRelease', got=(result, detail))
        events = leases(a, 1)
        expect(events == [(0, '', a.client_id, L_RELEASED)], 'Lease event Released', events=events)
        result, detail, _ = a.lease_release()
        expect((result, detail) == (R_INVALID, D_WRONG_STATE), 'second release', got=(result, detail))
    finally:
        a.close()
    settle(ctx)
    return 'release gives Ok and Lease(Released); releasing again is WrongState'


def scenario_E_exclusive_ops_cli(ctx):
    a = RawClient('excl-a')
    try:
        expect(a.lease_take()[:2] == (R_OK, 0), 'LeaseTake')
        for command in ('save', 'reboot'):
            refused = via('base', command, code=5)
            expect(refused['detail'] == D_LEASE_REQUIRED and refused['result'] == R_BUSY,
                   f'{command} while another client holds the lease', envelope=refused)
        original = data(via('base', 'get', '0:0:4'))['typed_values'][0]
        config = ctx['tmp'] / 'lease-config.json'
        config.write_text(json.dumps({'version': 1, 'system': {'watchdog_ms': 300}}), encoding='utf-8')
        diff = data(via('base', 'config', 'diff', str(config), '--patch'))
        expect(diff['has_changes'] and any('lease' in guard for guard in diff['guards']), 'config diff reports the lease')
        refused = via('base', 'config', 'apply', str(config), '--patch', code=5)
        expect(refused['detail'] == D_LEASE_REQUIRED and refused['result'] == R_BUSY,
               'config apply refuses while another client holds the lease', envelope=refused)
        expect(data(via('base', 'get', '0:0:4'))['typed_values'] == [original], 'config refused before a live write')
        try:
            expect(data(via('base', 'set', '0:0:4=300'))['typed_values'] == [300], 'a live param set is open to all')
        finally:
            via('base', 'set', f'0:0:4={original}')
        expect(a.lease_release()[:2] == (R_OK, 0), 'LeaseRelease')
        a.pump(0.5)     # let the release's DISARM/clear handoff finish (a Take now would wait for it)
        saved = via('base', 'save', lease=True)
        expect(saved['ok'], '--lease save', envelope=saved)
        run = subprocess.run([CLI, '--endpoint', AGENT_URL, '--token', TOKEN, '--lease', 'info'],
                             capture_output=True, text=True, timeout=20)
        expect(run.returncode == 2, '--lease without --device is a usage error', rc=run.returncode, stderr=run.stderr)
        cli(AGENT_URL, 'info', token=TOKEN, lease=True, code=2)
    finally:
        a.close()
    settle(ctx)
    return 'save, reboot and config apply require the held lease; live set remains open; --lease save works'


def scenario_F_client_list(ctx):
    a, b = RawClient('list-a', kind=KIND_ROS), RawClient('list-b', kind=KIND_GUI)
    try:
        def listed():
            return data(via('base', 'agent-clients', client_name='list-cli'))['clients']
        clients = listed()
        by_name = {c['name']: c for c in clients}
        expect({'list-a', 'list-b', 'list-cli'} <= set(by_name) and not any(c['holder'] for c in clients),
               'agent-clients lists both raw clients and the CLI, no holder', clients=clients)
        expect(by_name['list-a']['client_id'] == a.client_id and by_name['list-b']['client_id'] == b.client_id,
               'client ids', clients=clients)
        expect((by_name['list-a']['kind'], by_name['list-b']['kind'], by_name['list-cli']['kind']) == ('ros', 'gui', 'cli'),
               'agent-clients reports each Hello kind', clients=clients)
        expect(a.lease_take()[:2] == (R_OK, 0), 'LeaseTake')
        grant = [parse_lease(e) + (lease_kind(e),) for e in b.wait_events(EV_LEASE, 1, 5)]
        expect(grant[-1][0] == a.client_id and grant[-1][4] == KIND_ROS, 'the Lease event carries the holder kind',
               grant=grant)
        clients = listed()
        holders = [c for c in clients if c['holder']]
        expect(len(holders) == 1 and holders[0]['name'] == 'list-a' and holders[0]['client_id'] == a.client_id,
               'exactly one holder, A', clients=clients)
        devices = wait_devices(lambda d: d['base']['holder_id'] == a.client_id, 'holder in agent-devices')
        expect(devices['base']['holder_name'] == 'list-a' and devices['base']['holder_kind'] == 'ros',
               'agent-devices holder_name and holder_kind', devices=devices)
        run = subprocess.run([CLI, '--endpoint', AGENT_URL, '--token', TOKEN, 'agent-devices'],
                             capture_output=True, text=True, timeout=20)
        expect(run.stdout.splitlines()[0].endswith(f' holder={a.client_id}:list-a (ros)'),
               'readable agent-devices shows the holder', stdout=run.stdout)
        run = subprocess.run([CLI, '--endpoint', AGENT_URL, '--device', 'base', '--token', TOKEN, 'agent-clients'],
                             capture_output=True, text=True, timeout=20)
        expect(f'{a.client_id} list-a (ros) [holder]' in run.stdout.splitlines() and run.returncode == 0,
               'readable agent-clients marks the holder', stdout=run.stdout, stderr=run.stderr)
        expect(a.lease_release()[:2] == (R_OK, 0), 'LeaseRelease')
        clients = listed()
        expect(not any(c['holder'] for c in clients), 'no holder after release', clients=clients)
        cli(AGENT_URL, 'agent-clients', token=TOKEN, code=2)
    finally:
        a.close()
        b.close()
    settle(ctx)
    return 'agent-clients lists raw clients and the CLI with exactly one holder; agent-devices shows holder_id/holder_name'


def scenario_G_history_on_connect(ctx):
    a, _ = arm_holder(ctx, 'hist-a')
    try:
        a.request(FAM_SYSTEM, OP_DISARM)
        a.pump(0.3)
    finally:
        a.close()
    settle(ctx)
    time.sleep(0.3)
    c = RawClient('hist-c')
    try:
        c.pump(0.5)
        # Arrival order: Hello answer, History chunks, ClockModel, before any device frame.
        order = c.order
        expect(order and order[0] == T_AGENT_RESPONSE, 'first frame is the Hello answer', order=order[:8])
        events = [bytes(f) for f in c.frames[T_AGENT_EVENT]]
        kinds = [f[1] for f in events]
        histories = [f for f in events if f[1] == EV_HISTORY]
        clock_at = kinds.index(EV_CLOCK)
        expect(histories and kinds[:len(histories)] == [EV_HISTORY] * len(histories) and clock_at == len(histories),
               'History chunks, then one ClockModel', kinds=kinds[:12])
        expect(order[1:clock_at + 2] == [T_AGENT_EVENT] * (clock_at + 1), 'no device frame before the ClockModel',
               order=order[:12])
        expect(len(events[clock_at]) == 2 + 69, 'ClockModel body is 69 bytes', length=len(events[clock_at]) - 2)
        entries = []
        for n, frame in enumerate(histories):
            last, count = frame[2], frame[3]
            expect(last == (1 if n == len(histories) - 1 else 0), 'History last flag', n=n, last=last)
            at = 4
            for _ in range(count):
                kind, _ms, length = struct.unpack_from('<BQB', frame, at)
                entries.append((kind, bytes(frame[at + 10:at + 10 + length])))
                at += 10 + length
            expect(at == len(frame), 'History chunk length', at=at, length=len(frame))
        kinds_seen = {k for k, _ in entries}
        expect({H_ONLINE, H_LEASE, H_ARM} <= kinds_seen, 'History has Online, Lease and Arm entries', kinds=sorted(kinds_seen))
        expect(any(k == H_ONLINE and b == bytes([len(BASE_ID) // 2]) + bytes.fromhex(BASE_ID) for k, b in entries),
               'Online history carries the length-prefixed device ID')
        arms = [(b[0], b[1]) for k, b in entries if k == H_ARM]
        expect(any(s == ARM_ARMED for s, _ in arms) and arms[-1][0] == ARM_DISARMED, 'Arm entries show arm then disarm',
               arms=arms[-6:])
        summary = f'{len(entries)} entries in {len(histories)} chunk(s)'
    finally:
        c.close()
    settle(ctx)
    return f'a new client first gets History ({summary}) with Online/Lease/Arm entries, then a 69-byte ClockModel, before device frames'


def scenario_H_clock(ctx):
    time.sleep(2.0)
    c = RawClient('clk-c')
    lobby = RawClient('clk-lobby', '')
    try:
        c.pump(0.3)
        clock = c.take_events(EV_CLOCK)
        expect(clock and len(clock[-1]) == 69 and clock[-1][0] & 1, 'ClockModel offset_valid on connect',
               flags=[b[0] for b in clock])
        for client in (c, lobby):
            first = client.agent_request(OP_TIME_PING)
            time.sleep(0.05)
            second = client.agent_request(OP_TIME_PING)
            expect(first[:2] == (R_OK, 0) and second[:2] == (R_OK, 0) and len(first[2]) == 8 and len(second[2]) == 8,
                   f'{client.name}: TimePing answers', first=first, second=second)
            t1, t2 = struct.unpack('<Q', first[2])[0], struct.unpack('<Q', second[2])[0]
            expect(t2 > t1, f'{client.name}: agent time increases', t1=t1, t2=t2)
        sync = data(via('base', 'time-sync', '2', timeout=30))
        samples = sync['samples']
        expect(len(samples) >= 5, 'time-sync took samples through the agent', count=len(samples))
        last = samples[-1]
        expect(last['model']['offset_valid'] and last['mapping_valid'],
               'the composed clock model is valid (library path)', sample=last)
    finally:
        c.close()
        lobby.close()
    return 'ClockModel valid on connect; TimePing increases (device and lobby); CLI time-sync through the agent maps device time'


def scenario_I_per_device(ctx):
    a = RawClient('dev-a')
    r = RawClient('dev-r', 'arm')
    try:
        expect(a.lease_take()[:2] == (R_OK, 0), 'LeaseTake on base')
        expect(r.lease_take()[:2] == (R_OK, 0), 'LeaseTake on arm is granted independently')
        devices = wait_devices(lambda d: d['base']['holder_id'] == a.client_id and d['arm']['holder_id'] == r.client_id,
                               'both holders in ListDevices')
        expect(devices['base']['holder_name'] == 'dev-a' and devices['arm']['holder_name'] == 'dev-r',
               'holder names', devices=devices)
    finally:
        a.close()
        r.close()
    settle(ctx)
    settle(ctx, 'arm')
    return 'a holds base, another client holds arm; both holders show in ListDevices'


def scenario_J_lobby_ops(ctx):
    lobby = RawClient('j-lobby', '')
    dev = RawClient('j-dev')
    try:
        for op in (OP_LEASE_TAKE, OP_LEASE_RELEASE, OP_CLIENT_LIST):
            result, detail, _ = lobby.agent_request(op)
            expect((result, detail) == (R_INVALID, D_WRONG_STATE), f'lobby op {op}', got=(result, detail))
        for client in (lobby, dev):
            result, detail, _ = client.agent_request(99)
            expect((result, detail) == (R_INVALID, D_UNSUPPORTED), f'{client.name}: unknown op', got=(result, detail))
        result, detail, _ = lobby.agent_request(OP_LIST_DEVICES)
        expect(result == R_OK, 'the lobby is still usable')
    finally:
        lobby.close()
        dev.close()
    settle(ctx)
    return 'lobby LeaseTake/LeaseRelease/ClientList are WrongState; an unknown op is Unsupported'


def scenario_K_device_connection_cap(ctx):
    # 16 device connections with 32-byte names: ClientList still fits one
    # frame; a 17th Hello is refused NoMemory/Capacity before any device frame.
    clients = [RawClient(f'k{i:02d}-' + 'x' * 28) for i in range(16)]
    try:
        result, detail, body = clients[0].agent_request(OP_CLIENT_LIST)
        expect(result == R_OK, 'ClientList with 16 clients', result=result, detail=detail)
        expect(body[0] == 16 and len(body) == 1 + 16 * (2 + 1 + 32 + 1 + 1), 'all 16 records', count=body[0], size=len(body))
        extra = RawClient('k-extra', hello=False)
        try:
            extra.send_hello()
            reply = extra.take(T_AGENT_RESPONSE, 5)
            expect((reply[3], reply[4]) == (R_NO_MEMORY, D_CAPACITY), 'the 17th connection is refused',
                   result=reply[3], detail=reply[4])
            expect(extra.wait_eof(3), 'the refused connection is closed')
            expect(not extra.frames[T_STATUS], 'no device frame reached the refused connection')
        finally:
            extra.close()
    finally:
        for c in clients:
            c.close()
    settle(ctx)
    return '16 device connections fit one ClientList; a 17th Hello is NoMemory/Capacity'


# ------------------------------------------------------------- discovery (mDNS)

def lan_ipv4():
    """The host's first non-loopback global IPv4 address, or None."""
    try:
        out = subprocess.run(['ip', '-4', '-o', 'addr', 'show', 'scope', 'global'], capture_output=True, text=True,
                             timeout=10).stdout
        for line in out.splitlines():
            fields = line.split()
            if 'inet' in fields and fields[1] != 'lo':   # a loopback device is not a LAN (WSL puts a global address on lo)
                address = fields[fields.index('inet') + 1].split('/')[0]
                if not address.startswith('127.'):
                    return address
    except (OSError, subprocess.SubprocessError):
        pass
    try:
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as probe:
            probe.connect(('192.0.2.1', 9))   # no packet is sent; this only selects a route
            address = probe.getsockname()[0]
            return None if address.startswith('127.') or address == '0.0.0.0' else address
    except OSError:
        return None


def cli_local(*command, code=0, timeout=30):
    """The CLI with --json and no endpoint (agent-browse); return the envelope."""
    run = subprocess.run([CLI, '--json', *command], capture_output=True, text=True, timeout=timeout)
    lines = run.stdout.strip().splitlines()
    expect(run.returncode == code, f'{command}: exit {run.returncode}, wanted {code}', stdout=run.stdout, stderr=run.stderr)
    expect(len(lines) == 1, f'{command}: stdout holds exactly one envelope', stdout=run.stdout, stderr=run.stderr)
    envelope = json.loads(lines[0])
    expect(envelope['ok'] == (code == 0), f'{command}: ok flag', envelope=envelope)
    return envelope


def browse(timeout_ms=2000):
    return data(cli_local('agent-browse', '--timeout-ms', str(timeout_ms)))['agents']


def browse_until(predicate, timeout_ms=2000, attempts=3):
    """Browse up to `attempts` times until predicate(agents) holds; return the last list."""
    agents = []
    for _ in range(attempts):
        agents = browse(timeout_ms)
        if predicate(agents):
            break
    return agents


def start_lan_agent(ctx, label, ip, name, advertise=True):
    """A vdev and a second agent bound to `ip` (an ephemeral port) with its own device."""
    vdev, vdev_url = start_vdev(f'vdev-{label}', ctx['vdev'], ctx['tmp'] / label)
    argv = [ctx['agent_exe'], '--bind', ip, '--port', '0', '--token', TOKEN, '--device', f'disc={vdev_url}',
            '--retry-ms', '300', '--hello-timeout-ms', '500', '--name', name]
    if not advertise:
        argv.append('--no-advertise')
    agent = Proc(f'agent-{label}', argv)
    url = agent.next_line(15, 'READY ')[len('READY '):]
    expect(url.startswith(f'tcp://{ip}:'), f'{label} agent READY line', line=url)
    return agent, vdev, int(url.rsplit(':', 1)[1])


def scenario_L_discovery_lan(ctx):
    # An agent on a LAN address advertises _drivelink._tcp; agent-browse finds it
    # with the right address, protocol and version, and its goodbye removes it.
    ip = lan_ipv4()
    if ip is None:
        print('skipped: no non-loopback IPv4 address', flush=True)
        return 'skipped: no non-loopback IPv4 address'
    name = f'itest-{os.getpid()}'
    version = subprocess.run([ctx['agent_exe'], '--version'], capture_output=True, text=True, timeout=10).stdout.split()[-1]
    agent, vdev, port = start_lan_agent(ctx, 'disc-lan', ip, name)
    try:
        agents = browse_until(lambda found: any(a['instance'] == name for a in found))
        mine = [a for a in agents if a['instance'] == name]
        expect(len(mine) == 1, 'the advertised agent is listed once', agents=agents)
        found = mine[0]
        expect(found['address'] == f'{ip}:{port}', 'address', found=found, wanted=f'{ip}:{port}')
        expect(found['endpoint'] == f'tcp://{ip}:{port}', 'endpoint', found=found)
        expect(found['port'] == port and ip in found['addresses'], 'port and addresses', found=found)
        expect(found['proto'] == AGENT_VERSION, 'proto is the agent protocol version', found=found)
        expect(found['version'] == version, 'version is the agent version', found=found, wanted=version)
        # The readable form: one line per agent with the same facts.
        run = subprocess.run([CLI, 'agent-browse', '--timeout-ms', '2000'], capture_output=True, text=True, timeout=30)
        expect(run.returncode == 0, 'readable agent-browse exits 0', stderr=run.stderr)
        lines = [line for line in run.stdout.splitlines() if line.startswith(name + ' ')]
        expect(len(lines) == 1 and f' {ip}:{port} protocol {AGENT_VERSION} DriveLink {version} ' in lines[0],
               'readable line', stdout=run.stdout)
        # The endpoint it reports is a working agent endpoint.
        devices = data(cli(found['endpoint'], 'agent-devices', token=TOKEN))['devices']
        expect([d['alias'] for d in devices] == ['disc'], 'the found endpoint is the agent', devices=devices)
        code = agent.terminate()
        expect(code == 0, 'second agent stops on SIGTERM', code=code)
        gone = browse_until(lambda found: not any(a['instance'] == name for a in found))
        expect(not any(a['instance'] == name for a in gone), 'a stopped agent is no longer listed (goodbye)', agents=gone)
    finally:
        agent.kill()
        vdev.kill()
    return f'{name} found at {ip}:{port} (proto {AGENT_VERSION}, version {version}); gone after SIGTERM'


def scenario_M_discovery_quiet(ctx):
    # A loopback agent and a --no-advertise agent on a LAN address never appear.
    ip = lan_ipv4()
    if ip is None:
        print('skipped: no non-loopback IPv4 address', flush=True)
        return 'skipped: no non-loopback IPv4 address'
    name = f'quiet-{os.getpid()}'
    loopback_port = int(AGENT_URL.rsplit(':', 1)[1])
    agent, vdev, port = start_lan_agent(ctx, 'disc-quiet', ip, name, advertise=False)
    try:
        time.sleep(1)   # an announcement, if one wrongly went out, has landed
        agents = browse(1500)
        expect(not any(a['instance'] == name for a in agents), 'a --no-advertise agent is not listed', agents=agents)
        expect(not any(a['port'] == port and ip in a['addresses'] for a in agents),
               'a --no-advertise agent is not listed under another name', agents=agents)
        expect(not any(a['port'] == loopback_port and any(x.startswith('127.') for x in a['addresses'] + [a['from']])
                       for a in agents), 'a loopback agent is not listed', agents=agents)
        run = subprocess.run([CLI, 'agent-browse', '--timeout-ms', '1500'], capture_output=True, text=True, timeout=30)
        expect(run.returncode == 0 and name not in run.stdout, 'readable output omits it too', stdout=run.stdout)
    finally:
        agent.kill()
        vdev.kill()
    return f'neither the loopback agent (port {loopback_port}) nor {name} at {ip}:{port} is listed'


def scenario_N_browse_usage(ctx):
    # agent-browse takes no endpoint, device, token or arguments, and a window of 100..10000 ms.
    for command in (['agent-browse', '--timeout-ms', '50'], ['agent-browse', '--timeout-ms', '20000'],
                    ['agent-browse', 'extra']):
        cli_local(*command, code=2)
    for options in (['--endpoint', AGENT_URL], ['--device', 'base'], ['--token', TOKEN]):
        run = subprocess.run([CLI, '--json', *options, 'agent-browse'], capture_output=True, text=True, timeout=30)
        expect(run.returncode == 2, f'{options[0]} with agent-browse is a usage error', stdout=run.stdout, stderr=run.stderr)
    return 'agent-browse refuses --endpoint/--device/--token, arguments and a window outside 100..10000 ms (exit 2)'


def scenario_O_no_devices(ctx):
    # The packaged config lists no devices (H3c): the agent starts, answers an
    # empty device list, refuses a device Hello and stops cleanly on SIGTERM.
    agent = Proc('agent-empty', [ctx['agent_exe'], '--port', '0', '--token', TOKEN, '--no-advertise'])
    try:
        url = agent.next_line(15, 'READY ')[len('READY '):]
        devices = data(cli(url, 'agent-devices', token=TOKEN))['devices']
        expect(devices == [], 'no devices listed', devices=devices)
        unknown = cli(url, 'info', device='base', token=TOKEN, code=5)
        expect(unknown['detail'] == D_UNKNOWN_DEVICE, 'a device Hello is UnknownDevice', envelope=unknown)
        code = agent.terminate()
        expect(code == 0, 'SIGTERM exits 0', code=code, **agent.diag())
    finally:
        agent.kill()
    return 'an agent with no devices lists none, refuses a device Hello (UnknownDevice) and exits 0 on SIGTERM'


def scenario_P_pending_setting(ctx):
    # A reboot_required system setting (vdev's test-only one) through an agent of its own.
    vdev, vdev_url = start_vdev('vdev-setting', ctx['vdev'], ctx['tmp'] / 'setting', extra=('--test-setting',))
    agent = Proc('agent-setting', [ctx['agent_exe'], '--port', '0', '--token', TOKEN, '--device', f'set={vdev_url}',
                                   '--retry-ms', '300', '--no-advertise'])
    setting = '0:0:32512'

    def run(*command):
        return data(cli(url, *command, device='set', token=TOKEN))

    def views():
        return [run(op, setting)['typed_values'][0] for op in ('get', 'get-pending')]

    def ready(values):
        deadline = time.monotonic() + 20
        while True:
            try:
                expect(views() == values, f'running and pending are {values}')
                return
            except Fail:  # the agent is (re)connecting to the device
                if time.monotonic() >= deadline:
                    raise
                time.sleep(0.3)

    try:
        url = agent.next_line(15, 'READY ')[len('READY '):]
        ready([10, 10])
        expect(run('set', f'{setting}=25')['pending_reboot'], 'SET stages')
        expect(views() == [10, 25], 'staged, not running')
        run('discard')
        expect(views() == [10, 10], 'DISCARD drops it')
        run('set', f'{setting}=40')
        run('save')
        expect(views() == [10, 40], 'saved, not running')
        run('reboot')
        ready([40, 40])
    finally:
        agent.kill()
        vdev.kill()
    return 'a reboot_required system setting is staged, discarded, saved and runs after a reboot through the agent'


def scenario_S_aux_layout(ctx):
    # An aux layout through an agent of its own (aux controller Phase 5b): vdev's
    # bus.sim and link.aux and an aux type, added, saved and rebooted through the
    # agent; the link reaches cyclic and the aux type runs on it.
    vdev, vdev_url = start_vdev('vdev-aux', ctx['vdev'], ctx['tmp'] / 'aux')
    agent = Proc('agent-aux', [ctx['agent_exe'], '--port', '0', '--token', TOKEN, '--device', f'aux={vdev_url}',
                               '--retry-ms', '300', '--no-advertise'])
    bus_sim, link, servo, cascade = 0x42, 0x48, 0x26, 0x27

    def run(*command):
        return data(cli(url, *map(str, command), device='aux', token=TOKEN))

    def wait_for(predicate, what, timeout=20):
        deadline = time.monotonic() + timeout
        while True:
            try:
                if predicate():
                    return
            except Fail:  # the agent is (re)connecting to the device
                pass
            if time.monotonic() >= deadline:
                fail(f'timed out waiting for {what}')
            time.sleep(0.3)

    try:
        url = agent.next_line(15, 'READY ')[len('READY '):]
        wait_for(lambda: run('info'), 'the device through the agent')
        names = {t['type']: t['name'] for t in run('types')}
        expect(names.get(bus_sim) == 'bus.sim' and names.get(link) == 'link.aux'
               and names.get(servo) == 'actuator.aux_servo_pwm'
               and names.get(cascade) == 'controller.aux_cascade_pid', 'aux types by name', names=names)
        bus = run('add', bus_sim, 'aux_bus', 0)['instance']
        node = run('add', link, 'aux0', 0)['instance']
        arm = run('add', servo, 'aux_servo', 0)['instance']
        pid = run('add', cascade, 'aux_pid', 0)['instance']
        items = {item['name']: item['id'] for item in run('items', cascade)}
        prefix = f'{cascade}:{pid}'
        pins = dict(node=(link << 8) | node, pwm_pin=1, dir_pin=2, pin_a=3, pin_b=4, motor_unit=0, encoder_unit=0)
        run('set', f'{link}:{node}:1={(bus_sim << 8) | bus}', f'{servo}:{arm}:14={(link << 8) | node}',
            f'{servo}:{arm}:1=5', f'{servo}:{arm}:15=0', f'{servo}:{arm}:16=0',
            *(f'{prefix}:{items[name]}={value}' for name, value in pins.items()))
        run('save')
        run('reboot')
        # The node raises LinkDown at start and clears it once the link is
        # cyclic. (Its state is a signal: a group would end with each CLI
        # client.)
        def cyclic():
            for entry in run('diag-entries'):
                if entry['source'] == link and entry['code'] == 2 and entry['instance'] == node:
                    return not entry['state'] & 2
            return False
        wait_for(cyclic, 'a cyclic link (LinkDown cleared)')
        states = {(r['type'], r['instance']): r['state'] for r in run('instances')}
        expect(all(states.get(key) == 0 for key in ((servo, arm), (link, node), (cascade, pid))),
               'the aux instances run', states=states)
        ready = f'{prefix}:{items["params_ready"]}'
        run('set', f'{prefix}:{items["vel.kp"]}=0.25')
        wait_for(lambda: run('action', ready)['values'][0] == 1, 'the latest gain acknowledgement')
    finally:
        agent.kill()
        vdev.kill()
    return 'aux servo and closed-loop motor saved and rebooted through the agent, with live gains acknowledged'


def scenario_Q_group_limits(ctx):
    # A PTY vdev keeps its port across a REBOOT: the agent sees the Boot and must take
    # the new group pools, which are settings, from the device.
    vdev = Proc('vdev-limits', [ctx['vdev'], '--pty', '--state', str(ctx['tmp'] / 'limits')])
    agent = None

    def run(*command, code=0, lease=False):
        return cli(url, *command, device='lim', token=TOKEN, code=code, lease=lease)

    def capacity():
        g = data(run('groups'))
        return [g['subscription_capacity'], g['command_capacity']]

    def ready(values):
        deadline = time.monotonic() + 20
        while True:
            try:
                expect(capacity() == values, f'the pools are {values}')
                return
            except Fail:
                if time.monotonic() >= deadline:
                    raise
                time.sleep(0.3)

    try:
        port = vdev.next_line(15, 'READY ')[len('READY '):]
        agent = Proc('agent-limits', [ctx['agent_exe'], '--port', '0', '--token', TOKEN, '--device', f'lim={port}',
                                      '--retry-ms', '300', '--no-advertise'])
        url = agent.next_line(15, 'READY ')[len('READY '):]
        ready([8, 8])
        refused = run('sub-config', '11', '1', '1', '5:1:256', code=5)
        expect(refused['detail'] == D_CAPACITY, 'id 11 is past the pool', envelope=refused)
        expect(data(run('set', '0:0:18=12', '0:0:19=10'))['pending_reboot'], 'the limits are staged')
        run('save')
        run('reboot')
        ready([12, 10])
        # A client's ids reach the new size; the device has the slot.
        run('sub-config', '11', '1', '1', '5:1:256')
        run('set', '0:0:18=3', '0:0:19=8')
        run('save')
        run('reboot')
        ready([3, 8])
        config = ctx['tmp'] / 'reboot-config.json'
        exported = data(run('config', 'export'))['config']
        exported.setdefault('system', {})['limits.sub_groups'] = 5
        config.write_text(json.dumps(exported), encoding='utf-8')
        applied = data(run('config', 'apply', str(config), '--reboot', '--wait', lease=True))
        expect(applied['saved'] and applied['rebooted'] and applied['post_reboot_verification']['ok'],
               'config apply saves and verifies a reboot over a surviving agent connection', applied=applied)
        ready([5, 8])
        expect(not data(run('config', 'diff', str(config)))['has_changes'], 'config diff is empty after reboot')
    finally:
        if agent is not None:
            agent.kill()
        vdev.kill()
    return 'group pools follow system limits across Boot, including config apply with --lease and --wait'


def scenario_R_link_trial_pty(ctx):
    # PTY vdev carries baud rates: test agent default auto-baud, confirming a trial on
    # reconnect to the same device id, keeping the found rate, reverting when a fixed-baud
    # agent cannot reach the trial rate, and enforcing the exclusive lease rule on LINK_CONFIRM.
    state_dir = ctx['tmp'] / 'link-pty'
    vdev = Proc('vdev-link', [ctx['vdev'], '--pty', '--link-trial-ms', '6000', '--state', str(state_dir)])
    agent = None

    def start_agent(label, spec):
        a = Proc(label, [ctx['agent_exe'], '--port', '0', '--token', TOKEN, '--device', spec,
                         '--retry-ms', '300', '--no-advertise'])
        return a, a.next_line(15, 'READY ')[len('READY '):]

    def wait_running_baud(url, expected_enum, timeout=20):
        deadline = time.monotonic() + timeout
        last = None
        while time.monotonic() < deadline:
            try:
                info = data(cli(url, 'info', device='lnk', token=TOKEN))
                running = data(cli(url, 'get', '0:0:48', device='lnk', token=TOKEN))['typed_values'][0]
                nxt = data(cli(url, 'get-pending', '0:0:48', device='lnk', token=TOKEN))['typed_values'][0]
                last = (running, nxt, info['link_trial_ms'])
                if running == expected_enum and nxt == expected_enum and info['link_trial_ms'] == 0:
                    return info
            except Fail:
                pass
            time.sleep(0.3)
        fail(f'timeout waiting for running/next link.baud == {expected_enum} and link_trial_ms == 0', last=last)

    try:
        port = vdev.next_line(15, 'READY ')[len('READY '):]
        # 1. Default baud ("auto"): connects at 921600 (enum 3), changes to 115200 (enum 0),
        #    agent reconnects to the same device id, confirms the trial, and keeps 115200.
        agent, url = start_agent('agent-link-auto', f'lnk={port}')
        wait_running_baud(url, 3)
        cli(url, 'set', '0:0:48=0', device='lnk', token=TOKEN)
        cli(url, 'save', device='lnk', token=TOKEN)
        reboot = data(cli(url, 'reboot', device='lnk', token=TOKEN))
        expect(reboot.get('link_trial_pending') is True and reboot.get('trial_baud') == 115200,
               'CLI reboot notes pending link trial', reboot=reboot)
        wait_running_baud(url, 0)

        # 2. Second change to 460800 (enum 2), then restart agent with fixed @460800 and test revert.
        cli(url, 'set', '0:0:48=2', device='lnk', token=TOKEN)
        cli(url, 'save', device='lnk', token=TOKEN)
        cli(url, 'reboot', device='lnk', token=TOKEN)
        wait_running_baud(url, 2)
        agent.terminate()
        agent = None

        # 3. Fixed-baud agent at 460800 cannot reach 230400 (enum 1): trial reverts to 460800.
        agent, url = start_agent('agent-link-fixed', f'lnk={port}@460800')
        wait_running_baud(url, 2)
        cli(url, 'set', '0:0:48=1', device='lnk', token=TOKEN)
        cli(url, 'save', device='lnk', token=TOKEN)
        cli(url, 'reboot', device='lnk', token=TOKEN)
        time.sleep(2.5)   # device is in its 6 s trial at 230400; fixed-baud agent cannot confirm it
        wait_running_baud(url, 2, timeout=20)
        agent.terminate()
        agent = None

        # 4. First connect to a device already in a trial does NOT auto-confirm; client LINK_CONFIRM
        #    is exclusive (refused LeaseRequired while another client holds the lease, works with lease).
        cli(port, 'set', '0:0:48=3')   # back to 921600
        cli(port, 'save')
        cli(port, 'reboot')
        # Wait until vdev is running at 921600 in a trial before starting the fresh agent.
        deadline = time.monotonic() + 10
        while True:
            try:
                if data(cli(port, '--baud', '921600', 'info'))['link_trial_ms'] > 0:
                    break
            except Fail:
                pass
            expect(time.monotonic() < deadline, 'vdev did not enter trial at 921600')
            time.sleep(0.2)
        agent, url = start_agent('agent-link-excl', f'lnk={port}@auto')
        deadline = time.monotonic() + 15
        while True:
            try:
                info = data(cli(url, 'info', device='lnk', token=TOKEN))
                break
            except Fail:
                expect(time.monotonic() < deadline, 'fresh agent did not come online during trial')
                time.sleep(0.2)
        expect(info['link_trial_ms'] > 0, 'fresh agent must not confirm a trial on first connect', info=info)
        old_url = globals()['AGENT_URL']
        globals()['AGENT_URL'] = url
        holder = None
        try:
            holder = RawClient('link-holder', 'lnk')
            expect(holder.lease_take()[:2] == (R_OK, 0), 'holder takes lease')
            refused = cli(url, 'link-confirm', device='lnk', token=TOKEN, code=5)
            expect(refused['result'] == R_BUSY and refused['detail'] == D_LEASE_REQUIRED,
                   'LINK_CONFIRM without lease is refused LeaseRequired', envelope=refused)
            confirmed = data(cli(url, 'link-confirm', device='lnk', token=TOKEN, lease=True))
            expect(confirmed['confirmed'] is True and confirmed['outcome'] == 'confirmed',
                   'LINK_CONFIRM with --lease confirms the trial', confirmed=confirmed)
            expect(data(cli(url, 'info', device='lnk', token=TOKEN))['link_trial_ms'] == 0,
                   'trial cleared after LINK_CONFIRM')
        finally:
            if holder is not None:
                holder.close()
            globals()['AGENT_URL'] = old_url
    finally:
        if agent is not None:
            agent.kill()
        vdev.kill()
    return 'PTY link trial: auto-baud confirm on reconnect, fixed-baud revert, first-connect unconfirmed + exclusive LINK_CONFIRM'


def scenario_9_device_clean_after_agent(ctx):
    # The agent clears client groups when they leave. Only now can vdev be
    # asked directly (it serves one client, the agent held it until now).
    lobby = RawClient('t9-lobby', '')
    code = ctx['agent'].terminate()
    expect(code is not None, 'agent stopped')
    try:
        expect(lobby.wait_eof(5), 'the lobby connection closes when the agent stops')
        events = [bytes(f) for f in lobby.frames[T_AGENT_EVENT]]
        expect(events == [bytes([AGENT_VERSION, EV_CLOSING, 2])], 'Closing(Shutdown) before EOF', events=[f.hex() for f in events])
    finally:
        lobby.close()
    groups = data(direct_retry(ctx['base_url'], 'groups'))['groups']
    expect(not any(g['configured'] for g in groups), 'base has no configured group after the clients left', groups=groups)
    status = data(direct_retry(ctx['base_url'], 'status'))
    expect(status['arm_state'] == 0, 'base is disarmed', status=status)
    return f'after the agent stopped (exit {code}) vdev base has no configured group and is disarmed'


SCENARIOS = [scenario_1_agent_devices, scenario_2_access, scenario_3_same_as_direct, scenario_4_lease_required,
             scenario_5_groups, scenario_6_status_events, scenario_7_offline_and_back,
             scenario_8_client_sees_device_loss, scenario_10_hello_edge_cases, scenario_11_disarm_paths,
             scenario_12_lease_rule_raw, scenario_13_unmapped_groups, scenario_14_device_reboot,
             scenario_15_closing_events, scenario_16_slow_client,
             scenario_A_take_and_arm, scenario_B_take_preempts, scenario_C_holder_disconnect, scenario_D_release,
             scenario_E_exclusive_ops_cli, scenario_F_client_list, scenario_G_history_on_connect, scenario_H_clock,
             scenario_I_per_device, scenario_J_lobby_ops, scenario_K_device_connection_cap,
             scenario_L_discovery_lan, scenario_M_discovery_quiet, scenario_N_browse_usage,
             scenario_O_no_devices, scenario_P_pending_setting, scenario_Q_group_limits, scenario_R_link_trial_pty,
             scenario_S_aux_layout, scenario_9_device_clean_after_agent]


def main():
    global CLI, AGENT_URL
    ap = argparse.ArgumentParser()
    ap.add_argument('--agent', required=True)
    ap.add_argument('--cli', required=True)
    ap.add_argument('--vdev', required=True)
    args = ap.parse_args()
    if not sys.platform.startswith('linux'):
        print('SKIP agent integration is Linux only')
        return 0
    CLI = args.cli
    started = time.monotonic()
    with tempfile.TemporaryDirectory(prefix='drivelink-agent-it-') as tmp:
        tmp = Path(tmp)
        ctx = {'vdev': args.vdev, 'agent_exe': args.agent, 'tmp': tmp, 'arm_state': tmp / 'arm'}
        try:
            ctx['base'], ctx['base_url'] = start_vdev('vdev-base', args.vdev, tmp / 'base')
            ctx['arm'], ctx['arm_url'] = start_vdev('vdev-arm', args.vdev, ctx['arm_state'], device_id=ARM_ID)
            ctx['ref'], ctx['ref_url'] = start_vdev('vdev-ref', args.vdev, tmp / 'ref')
            ctx['arm_port'] = int(ctx['arm_url'].rsplit(':', 1)[1])
            add_actuator(ctx['base_url'])
            add_actuator(ctx['ref_url'])
            ctx['cmd_ref'] = (112, 0, 512)
            ctx['agent'] = Proc('agent', [args.agent, '--port', '0', '--token', TOKEN,
                                          '--device', f'base={ctx["base_url"]}', '--device', f'arm={ctx["arm_url"]}',
                                          '--retry-ms', '300', '--hello-timeout-ms', '500'])
            AGENT_URL = ctx['agent'].next_line(15, 'READY ')[len('READY '):]
            expect(AGENT_URL.startswith('tcp://127.0.0.1:'), 'agent READY line', line=AGENT_URL)
            for scenario in SCENARIOS:
                summary = scenario(ctx)
                print(f'PASS {scenario.__name__}: {summary}', flush=True)
            print(f'PASS agent integration ({len(SCENARIOS)} scenarios, {time.monotonic() - started:.0f} s)')
            return 0
        except Fail as failure:
            print(f'FAIL {failure}', file=sys.stderr)
            for proc in PROCS:
                if proc.name in ('agent',) or proc.name.startswith('vdev'):
                    for key, lines in proc.diag().items():
                        print(f'  {key}: {lines}', file=sys.stderr)
            return 1
        finally:
            for proc in PROCS:
                proc.kill()


if __name__ == '__main__':
    sys.exit(main())
