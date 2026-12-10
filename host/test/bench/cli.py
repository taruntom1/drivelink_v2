"""Invoke the shipped CLI and preserve the distinction between refusal and uncertainty."""
import json
import os
from pathlib import Path
import subprocess
import time


DEFAULT_TIMEOUT = 30
TRANSCRIPT_LIMIT = 8 * 1024 * 1024


def record_cli(destination, argv, **result):
    destination = destination or os.environ.get('DRIVELINK_HIL_CLI_LOG')
    if not destination:
        return
    path = Path(destination)
    if path.exists() and path.stat().st_size >= TRANSCRIPT_LIMIT:
        return
    entry = {'argv': argv, **{key: value[-8192:] if isinstance(value, str) else value
                            for key, value in result.items()}}
    with path.open('a', encoding='utf-8') as log:
        log.write(json.dumps(entry) + '\n')



class CliError(AssertionError):
    def __init__(self, command, exit_code, envelope, stderr, reason):
        self.command = command
        self.exit_code = exit_code
        self.envelope = envelope
        self.stderr_tail = stderr[-1000:]
        super().__init__((reason, command, exit_code, envelope, self.stderr_tail))


def retryable_rejection(command, result):
    """Only explicit rejections that guarantee the command had no effect.

    A group publisher can lose its single atomic claim to the loop, and
    `arm`/`ack-fault` can hit DisarmRaced from Core::monitor()'s disarmed
    kStopping sweep or a settling disarm. Unknown outcomes/timeouts and opaque
    module-action Busy responses are not retried.
    """
    if result.get('result') != 5:
        return False
    if result.get('detail') == 15:  # Withdrawn, before application
        return True
    if result.get('detail') == 42 and command[0] in ('arm', 'ack-fault'):
        return True  # DisarmRaced: kStopping sweep or settling disarm, before application
    return result.get('detail') == 14 and command[0] in (
        'sub-config', 'sub-enable', 'sub-clear', 'cmd-config', 'cmd-clear')


class Device:
    def __init__(self, cli_path, endpoint, *, transcript=None, env=None):
        self.cli_path, self.endpoint = cli_path, endpoint
        self.transcript = transcript
        self.env = env

    def argv(self, *command, json_mode=True):
        return [str(self.cli_path), '--endpoint', self.endpoint,
                *(['--json'] if json_mode else []), *map(str, command)]

    def _run(self, command, timeout):
        argv = self.argv(*command)
        try:
            result = subprocess.run(argv, capture_output=True, encoding='utf-8', env=self.env,
                                    timeout=DEFAULT_TIMEOUT if timeout is None else timeout)
            record_cli(self.transcript, argv, code=result.returncode, stdout=result.stdout, stderr=result.stderr)
            return result
        except subprocess.TimeoutExpired as error:
            record_cli(self.transcript, argv, error='timeout; outcome unknown')
            stderr = error.stderr or ''
            if isinstance(stderr, bytes):
                stderr = stderr.decode('utf-8', errors='replace')
            raise CliError(command, None, None, stderr, 'CLI timed out; outcome unknown') from error
        except UnicodeDecodeError as error:
            record_cli(self.transcript, argv, error='invalid UTF-8')
            raise CliError(command, None, None, '', 'invalid UTF-8 from CLI') from error

    def _envelope(self, command, result, output, accepted):
        try:
            envelope = json.loads(output)
        except json.JSONDecodeError as error:
            raise CliError(command, result.returncode, None, result.stderr,
                           ('invalid CLI JSON', output[-1000:])) from error
        if (result.returncode not in accepted or not isinstance(envelope, dict)
                or envelope.get('ok') is not (result.returncode == 0)):
            raise CliError(command, result.returncode, envelope, result.stderr, 'unexpected CLI result')
        return envelope

    def __call__(self, *command, code=0, timeout=None):
        for attempt in range(10):
            result = self._run(command, timeout)
            if code == 0 and result.returncode == 5 and command[0] != 'reboot':
                envelope = self._envelope(command, result, result.stdout, (5,))
                if retryable_rejection(command, envelope) and attempt < 9:
                    time.sleep(.02)
                    continue
            break
        envelope = self._envelope(command, result, result.stdout, (code,))
        return envelope.get('data', envelope)

    def frames(self, command, count):
        """Return the data from each successful NDJSON frame."""
        return [frame.get('data', frame) for frame in
                run_json(self.cli_path, self.endpoint, command, count, timeout=DEFAULT_TIMEOUT + count)]

    def outcome(self, *command, timeout=None):
        """Run a command that may be refused; return (exit code, envelope) for exit 0 or 5.

        Only rejections that guarantee no effect are retried (see retryable_rejection).
        """
        for attempt in range(10):
            result = self._run(command, timeout)
            envelope = self._envelope(command, result, result.stdout, (0, 5))
            if result.returncode == 5 and retryable_rejection(command, envelope) and attempt < 9:
                time.sleep(.02)
                continue
            return result.returncode, envelope

    def refused(self, *command):
        """Return whether the CLI explicitly refused the command (exit 5)."""
        result = self._run(command, None)
        self._envelope(command, result, result.stdout, (0, 5))
        return result.returncode == 5

    def connect(self, timeout=20, probe='info'):
        """Poll a readiness read, retrying only the expected reconnect errors."""
        deadline = time.monotonic() + timeout
        command = (probe,)
        while True:
            try:
                result = self._run(command, max(.001, deadline - time.monotonic()))
                envelope = self._envelope(command, result, result.stdout, (0,))
                return envelope.get('data', envelope)
            except CliError as error:
                rebooted = (error.exit_code == 6 and isinstance(error.envelope, dict)
                            and error.envelope.get('error') == 'device reboot during request')
                if (error.exit_code not in (3, 4) and not rebooted) or time.monotonic() >= deadline:
                    raise
            time.sleep(min(.05, max(0, deadline - time.monotonic())))

    def reboot(self, save=True, *, probe='info'):
        """Request REBOOT once, then poll the selected readiness read."""
        if save:
            self('save')
        self('reboot')
        return self.connect(probe=probe)


def run_json(cli_path, endpoint, *command, timeout):
    """Run an NDJSON command and return its successful envelopes."""
    device = Device(cli_path, endpoint)
    result = device._run(command, timeout)
    lines = [line for line in result.stdout.split('\n') if line.strip()]
    if not lines:
        raise CliError(command, result.returncode, None, result.stderr, 'CLI produced no envelopes')
    if result.returncode:
        device._envelope(command, result, lines[-1], (0,))
    return [device._envelope(command, result, line, (0,)) for line in lines]
