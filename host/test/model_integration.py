"""Exercise the public snapshot consumer against an independent real-core vdev."""
import argparse
import subprocess

from bench import Device, Vdev


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--probe', required=True)
    ap.add_argument('--cli', required=True)
    ap.add_argument('--vdev', required=True)
    args = ap.parse_args()
    with Vdev(args.vdev) as vdev:
        cli = Device(args.cli, vdev.endpoint)

        def restart(*extra):
            cli.endpoint = vdev.restart(*extra)

        def snapshot():
            result = subprocess.run([args.probe, vdev.endpoint], capture_output=True, text=True, timeout=30)
            assert result.returncode == 0, (result.stdout, result.stderr)
            rows = [line.split('\t') for line in result.stdout.splitlines()]
            instances = {(r[1], int(r[2]), int(r[3])): (int(r[4]), int(r[5]), r[6])
                         for r in rows if r[0] == 'INSTANCE'}
            params = {(r[1], int(r[2]), int(r[3]), int(r[4])): int(r[5])
                      for r in rows if r[0] == 'PARAM'}
            system = {int(r[1]): int(r[2]) for r in rows if r[0] == 'SYSTEM'}
            assert all(id_ in system for id_ in range(16, 23)), system
            assert next(int(r[1]) for r in rows if r[0] == 'CODES') > 0
            assert any(r == ['ENUM', '5', '3', '2', 'any'] for r in rows), rows
            return rows, instances, params

        def setting():
            rows, _, _ = snapshot()
            return [int(r[2]) for kind in ('SYSTEM', 'SYSTEM_PENDING') for r in rows if r[:2] == [kind, '32512']]

        rows, instances, params = snapshot()
        assert len(instances) == 4 and params['CONFIG', 5, 0, 1] == 1000
        # Keep a hole in the loop IDs and a pending-only instance.
        unused = cli('add', '5', 'hole')['instance']
        extra = cli('add', '5', 'sparse')['instance']
        cli('remove', '5', str(unused))
        cli('set', f'5:{extra}:1=125', f'5:{extra}:2=1', f'5:{extra}:3=2')
        motor = cli('add', '112', 'pending', str(extra))['instance']
        rows, instances, params = snapshot()
        assert ('CONFIG', 5, extra) not in instances
        assert ('PENDING', 5, unused) not in instances
        assert instances['PENDING', 112, motor] == (extra, 255, 'pending')
        assert params['PENDING', 5, extra, 1] == 125
        cli('save'); cli('reboot')
        rows, instances, params = snapshot()
        assert instances['CONFIG', 112, motor] == (extra, 0, 'pending')
        assert params['CONFIG', 5, extra, 1] == 125
        # One view removes an instance, another stages a label and placement.
        cli('label', '5', str(extra), 'renamed')
        cli('set', f'5:{extra}:3=0')
        cli('remove', '112', str(motor))
        rows, instances, params = snapshot()
        assert ('CONFIG', 112, motor) in instances and ('PENDING', 112, motor) not in instances
        assert instances['CONFIG', 5, extra][2] == 'sparse'
        assert instances['PENDING', 5, extra][2] == 'renamed'
        assert params['CONFIG', 5, extra, 3] == 2 and params['PENDING', 5, extra, 3] == 0
        cli('discard')
        # Native crash persistence drives real safe mode; no new vdev hook.
        for _ in range(3):
            restart()
        rows, instances, params = snapshot()
        assert int(next(r[1] for r in rows if r[0] == 'INFO')) & 8
        assert all(value[1] == 4 for key, value in instances.items() if key[0] == 'CONFIG')
        assert params['CONFIG', 5, extra, 1] == 125
        # A reboot_required system setting (test-only): both views, across
        # SAVE, a reboot, crashes and safe mode (which runs the default).
        cli('exit-safe-mode')
        restart('--test-setting'); cli('reboot')
        assert setting() == [10, 10]
        assert cli('set', '0:0:32512=25')['pending_reboot']
        assert setting() == [10, 25]
        cli('discard'); assert setting() == [10, 10]
        cli('set', '0:0:32512=40'); cli('revert'); assert setting() == [10, 40]
        cli('save'); assert setting() == [10, 40]
        cli('reboot'); assert setting() == [40, 40]
        for _ in range(3):
            restart('--test-setting')
        assert setting() == [10, 40]
        print('PASS device snapshots: discovery, limits, enums, sparse/pending layouts, reload and safe mode')


if __name__ == '__main__':
    main()
