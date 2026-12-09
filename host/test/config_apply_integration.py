"""Exercise the public config apply API on isolated virtual devices."""
import argparse
from contextlib import contextmanager
from pathlib import Path
import queue
import subprocess
import sys
import tempfile
import threading
import time


@contextmanager
def vdev(args, state, *options, pty=False):
    transport = ['--pty'] if pty else ['--port', '0']
    with subprocess.Popen([args.vdev, '--state', str(state), *transport, '--test-fast-status', *options],
                          stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True) as process:
        lines = queue.Queue()

        def collect():
            for line in process.stdout:
                lines.put(line.strip())
            lines.put(None)

        reader = threading.Thread(target=collect, daemon=True)
        reader.start()
        try:
            ready = lines.get(timeout=15)
            assert ready and ready.startswith('READY '), (ready, process.poll())
            yield ready[6:]
        finally:
            if process.poll() is None:
                process.kill()
            process.wait(timeout=10)
            reader.join(timeout=5)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--probe', required=True)
    parser.add_argument('--cli', required=True)
    parser.add_argument('--vdev', required=True)
    args = parser.parse_args()

    def probe(endpoint, scenario):
        completed = subprocess.run([args.probe, endpoint, scenario], capture_output=True, text=True, timeout=20)
        assert completed.returncode == 0, (scenario, completed.stdout, completed.stderr)
        print(completed.stdout.strip(), flush=True)

    def cli(endpoint, *command):
        return subprocess.run([args.cli, '--endpoint', endpoint, '--json', *command],
                              capture_output=True, text=True, timeout=10)

    def setup(endpoint, *command):
        completed = cli(endpoint, *command)
        assert completed.returncode == 0, (command, completed.stdout, completed.stderr)

    def reboot(endpoint):
        setup(endpoint, 'reboot')
        deadline = time.monotonic() + 5
        while True:
            completed = cli(endpoint, 'info')
            if completed.returncode == 0:
                return
            assert time.monotonic() < deadline, (completed.stdout, completed.stderr)
            time.sleep(0.05)

    with tempfile.TemporaryDirectory(prefix='drivelink-config-') as directory:
        root = Path(directory)
        with vdev(args, root / 'layout') as endpoint:
            probe(endpoint, 'stage-layout')
            reboot(endpoint)
            probe(endpoint, 'change-layout')
        with vdev(args, root / 'armed-guard') as endpoint:
            probe(endpoint, 'armed-guard')
        with vdev(args, root / 'dirty-guard') as endpoint:
            probe(endpoint, 'dirty-guard')
        with vdev(args, root / 'no-saved-discard') as endpoint:
            probe(endpoint, 'no-saved-discard')
        with vdev(args, root / 'safe-mode', '--safe-mode', '--test-setting') as endpoint:
            probe(endpoint, 'safe-mode')
        with vdev(args, root / 'link', '--link-trial-ms', '15000') as endpoint:
            setup(endpoint, 'set', '0:0:48=2')
            setup(endpoint, 'save')
            reboot(endpoint)
            probe(endpoint, 'link-trial')
        with vdev(args, root / 'first-save', '--test-setting', '--fail-writes-after', '1') as endpoint:
            probe(endpoint, 'first-save-refused')
        state = root / 'existing-save'
        with vdev(args, state, '--test-setting') as endpoint:
            setup(endpoint, 'name', 'baseline')
            setup(endpoint, 'save')
        with vdev(args, state, '--test-setting', '--fail-writes-after', '1') as endpoint:
            probe(endpoint, 'save-refused')
        with vdev(args, root / 'saved-pending', '--test-setting') as endpoint:
            probe(endpoint, 'saved-pending-rollback')
            reboot(endpoint)
            probe(endpoint, 'saved-pending-boot')
        with vdev(args, root / 'failed-servo') as endpoint:
            probe(endpoint, 'failed-servo')
            reboot(endpoint)
            probe(endpoint, 'verify-failed-servo')
        if sys.platform.startswith('linux'):
            with vdev(args, root / 'serial', pty=True) as endpoint:
                probe(endpoint, 'stage-layout')
                reboot(endpoint)
                probe(endpoint, 'change-layout')


if __name__ == '__main__':
    main()
