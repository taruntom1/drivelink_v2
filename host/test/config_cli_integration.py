"""Exercise declarative config through the shipped CLI and real-core vdev."""
import argparse
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import time

from config_apply_integration import vdev


def command(args, endpoint, *words, code=0, json_output=True, timeout_ms=None, agent_lease=False):
    argv = [args.cli, '--endpoint', endpoint]
    if json_output:
        argv.append('--json')
    if timeout_ms is not None:
        argv.extend(['--timeout-ms', str(timeout_ms)])
    if agent_lease:
        argv.extend(['--device', 'config-test', '--token', 'unused', '--lease'])
    process = subprocess.run([*argv, *map(str, words)], capture_output=True, encoding='utf-8', timeout=23)
    assert process.returncode == code, (words, code, process.returncode, process.stdout, process.stderr)
    if not json_output:
        return process.stdout
    envelope = json.loads(process.stdout)
    assert envelope['ok'] == (code == 0), envelope
    return envelope


def file(path, **keys):
    path.write_text(json.dumps({'version': 1, **keys}), encoding='utf-8')
    return path


def schema_matches(schema, config):
    try:
        from jsonschema import Draft202012Validator
    except ImportError:
        assert schema['$schema'] == 'https://json-schema.org/draft/2020-12/schema'
        assert set(schema['required']) == {'version', 'loops', 'instances'}
        assert set(config) <= schema['properties'].keys()
    else:
        Draft202012Validator.check_schema(schema)
        Draft202012Validator(schema).validate(config)


def setting(run, ref='0:0:4'):
    return run('get', ref)['data']['typed_values'][0]


def layout_workflow(run, root):
    export_path = root / 'config-β.yaml'
    schema_path = root / 'config.schema.json'
    schema_uri = './config.schema.json'
    exported = run('config', 'export', export_path, '--include-device-id', '--schema', schema_uri)['data']
    yaml = export_path.read_text(encoding='utf-8')
    assert yaml == exported['yaml'] and yaml.startswith(f'# yaml-language-server: $schema={schema_uri}\n')
    assert yaml == run('config', 'export', '--include-device-id', '--schema', schema_uri, json_output=False)
    config = exported['config']
    assert len(config['device']['id']) == 12
    schema = run('config', 'schema', schema_path)['data']['schema']
    assert schema == json.loads(schema_path.read_text(encoding='utf-8'))
    assert schema == json.loads(run('config', 'schema', json_output=False))
    schema_matches(schema, config)
    assert run('config', 'schema', '--patch')['data']['schema']['required'] == ['version']
    assert run('config', 'validate', export_path)['data']['valid']
    assert not run('config', 'diff', export_path)['data']['has_changes']

    config.setdefault('system', {})['limits.loops'] = 5
    config['device']['name'] = 'bench 🚀'
    config['loops']['smoke'] = {'rate_hz': 250, 'realtime': True}
    config['instances']['test-drive'] = {'type': 'actuator.mock', 'loop': 'smoke', 'params': {'deadband': 0.25}}
    config['instances']['test-drive']['params']['gain'] = 35
    export_path.write_text(json.dumps(config, ensure_ascii=False), encoding='utf-8')
    run('config', 'validate', export_path)
    diff = run('config', 'diff', export_path)['data']
    assert diff['has_changes'] and diff['reboot_required'] and not diff['guards'], diff
    assert {c['label'] for c in diff['loops'] if c['action'] == 'add'} == {'smoke'}, diff
    assert {c['label'] for c in diff['instances'] if c['action'] == 'add'} == {'test-drive'}, diff
    result = run('config', 'apply', export_path, '--reboot', '--wait')['data']
    assert result['saved'] and result['rebooted'] and result['pending_reboot'] is False, result
    assert result['post_reboot_verification']['ok'] and result['completed_operations'] >= 4, result
    diff = run('config', 'diff', export_path)['data']
    assert not diff['has_changes'] and not diff['reboot_required'], diff
    assert run('config', 'export')['data']['config']['device']['name'] == 'bench 🚀'
    assert setting(run, '0:0:16') == 5

    # Live-only apply, including an omitted param restored via --reset-defaults.
    overlay = root / 'overlay.yaml'
    overlay.write_text('version: 1\nsystem: {watchdog_ms: 321}\n', encoding='utf-8')
    applied = run('config', 'apply', overlay, '--patch', '--reboot', '--wait')['data']
    assert applied['saved'] and not applied['rebooted'] and applied['verification']['ok'], applied
    assert setting(run) == 321
    file(overlay, system={}, instances={'test-drive': {'type': 'actuator.mock', 'loop': 'smoke'}})
    changes = run('config', 'diff', overlay, '--patch', '--reset-defaults')['data']
    assert any(c['name'] == 'watchdog_ms' for c in changes['system']), changes
    run('config', 'apply', overlay, '--patch', '--reset-defaults')
    assert setting(run) == 200
    assert 'deadband' not in run('config', 'export')['data']['config']['instances']['test-drive'].get('params', {})

    file(overlay, system={'limits.loops': 6})
    staged = run('config', 'apply', overlay, '--patch')['data']
    assert staged['saved'] and staged['pending_reboot'] and not staged['rebooted'], staged
    file(overlay, system={'watchdog_ms': 350})
    applied = run('config', 'apply', overlay, '--patch', '--reboot', '--wait')['data']
    assert applied['saved'] and applied['pending_reboot'] and not applied['rebooted'], applied
    assert setting(run, '0:0:16') == 5


def guard_workflow(run, root):
    config = root / 'guard.json'
    file(config, system={'watchdog_ms': 123})
    # A slower control loop leaves time for native scheduling during the arm fixture.
    run('set', '5:0:1=100', '0:0:4=1000')
    run('save')
    run('cmd-config', '0', '0')
    run('arm')
    try:
        rejected = run('config', 'apply', config, '--patch', code=5)
        assert 'disarmed' in rejected['error'], rejected
        assert setting(run) == 1000
    finally:
        run('disarm')

    run('set', '0:0:4=600')
    diff = run('config', 'diff', config, '--patch')['data']
    assert any('unsaved edits' in guard for guard in diff['guards']), diff
    rejected = run('config', 'apply', config, '--patch', code=5)
    assert 'unsaved edits' in rejected['error'] and setting(run) == 600, rejected
    result = run('config', 'apply', config, '--patch', '--discard-pending')['data']
    assert result['discarded_pending'] and result['saved'] and setting(run) == 123, result

    run('add', 5, 'discard-me')
    run('set', '0:0:4=600')
    file(config, system={'watchdog_ms': 456},
         instances={'new-servo': {'type': 'actuator.servo_pwm', 'loop': 'discard-me'}})
    assert run('config', 'diff', config, '--patch')['data']['has_changes']
    failure = run('config', 'apply', config, '--patch', '--discard-pending', code=2)['data']
    assert failure['discarded_pending'] and failure['completed_operations'] == 0 and not failure['saved'], failure
    assert any(issue['path'] == 'instances.new-servo.loop' for issue in failure['issues']), failure
    assert setting(run) == 123
    assert all(entry['label'] not in ('discard-me', 'new-servo') for entry in run('instances', 'pending')['data'])

    file(config, device={'id': '000000000001'}, system={'watchdog_ms': 456})
    run('config', 'validate', config, '--patch')
    run('config', 'diff', config, '--patch', code=2)
    run('config', 'apply', config, '--patch', code=2)
    assert setting(run) == 123
    assert run('config', 'diff', config, '--patch', '--force-device')['data']['has_changes']
    run('config', 'apply', config, '--patch', '--force-device')
    assert setting(run) == 456
    for name, value in [('link.baud', '115200'), ('watchdog_ms', 1024)]:
        file(config, system={name: value})
        for verb in ('validate', 'diff', 'apply'):
            issues = run('config', verb, config, '--patch', code=2)['data']['issues']
            assert any(f'system.{name}' in issue['path'] for issue in issues), issues
        assert setting(run) == 456

    file(config, instances={'bad': {'type': 'actuator.servo_pwm', 'loop': 'sensor', 'params': {'pwm_pin': 20, 'unit': 2, 'ledc_timer': 0}}})
    failure = run('config', 'apply', config, '--patch', code=5)
    assert failure['detail'] and failure['data']['rollback'] == 'restored' and not failure['data']['saved'], failure
    assert all(entry['label'] != 'bad' for entry in run('instances', 'pending')['data'])

    run('set', '0:0:48=2')
    run('save')
    file(config, system={'limits.loops': 5, 'watchdog_ms': 123})
    failure = run('config', 'apply', config, '--patch', '--reboot', '--discard-pending', code=5)
    assert 'link-confirm' in failure['error'], failure
    assert setting(run) == 456 and setting(run, '0:0:16') == 4
    assert run('get-pending', '0:0:16')['data']['typed_values'] == [4]
    assert run('info')['data']['link_trial_ms'] == 0
    run('reboot')
    assert run('info')['data']['link_trial_ms'] > 0
    assert 'link-confirm' in run('config', 'apply', config, '--patch', '--reboot', code=5)['error']
    assert setting(run) == 456 and setting(run, '0:0:16') == 4


def status_rates(run, root):
    path = root / 'status-rate.json'
    for rate, watchdog in ((1, 250), (100, 300)):
        run('set', f'0:0:3={rate}')
        run('save')
        # The first frame can still be scheduled at the old cadence.
        run('status', json_output=False)
        file(path, system={'watchdog_ms': watchdog})
        assert run('config', 'diff', path, '--patch')['data']['has_changes']
        applied = run('config', 'apply', path, '--patch')['data']
        assert applied['saved'] and applied['completed_operations'] == 1, applied
        assert setting(run) == watchdog


def pending_replacement(run, root):
    path = file(root / 'pending-replacement.json',
                instances={'old-drive': {'type': 'actuator.mock', 'loop': 'control'}})
    run('config', 'apply', path, '--patch', '--reboot', '--wait')
    original = next(entry for entry in run('instances')['data'] if entry['label'] == 'old-drive')
    instance = original['instance']
    run('remove', 112, instance)
    run('add', 112, 'next-drive', original['loop'])
    run('save')
    replacement = next(entry for entry in run('instances', 'pending')['data'] if entry['label'] == 'next-drive')
    assert replacement['instance'] == instance, replacement
    gain = f'112:{instance}:2'
    assert setting(run, gain) == 10
    assert run('get-pending', gain)['data']['typed_values'] == [10]

    file(path, instances={'next-drive': {'type': 'actuator.mock', 'loop': 'control', 'params': {'gain': 35}}})
    for verb in ('validate', 'diff', 'apply'):
        rejected = run('config', verb, path, '--patch', code=2)['data']
        assert any(issue['path'] == 'instances.next-drive.params.gain' and 'reuses' in issue['message']
                   for issue in rejected['issues']), rejected
        if verb == 'apply':
            assert rejected['completed_operations'] == 0 and not rejected['saved'], rejected
    assert setting(run, gain) == 10
    assert run('get-pending', gain)['data']['typed_values'] == [10]


def verify_reboot_failure(run, root):
    config = file(root / 'reboot-failure.json',
                  instances={'failed-servo': {'type': 'actuator.servo_pwm', 'loop': 'sensor'}})
    failed = run('config', 'apply', config, '--patch', '--reboot', '--wait', code=5)['data']
    assert failed['saved'] and failed['rebooted'], failed
    non_running = failed['post_reboot_verification']['non_running']
    assert [entry['label'] for entry in non_running] == ['failed-servo'], failed


def reboot_timeout(run, root, control):
    config = file(root / 'timeout.json', system={'limits.loops': 5})
    control.write_text('1 drop-reboot 2\n', encoding='ascii')
    # The simulator observes the local control file on its polling cycle.
    time.sleep(0.25)
    failure = run('config', 'apply', config, '--patch', '--reboot', '--wait', '--wait-timeout-ms', '750',
                  code=4, timeout_ms=250)
    assert failure['outcome_unknown'] and failure['data']['saved'] and not failure['data']['rebooted'], failure
    control.write_text('2 stats\n', encoding='ascii')
    stats = control.with_suffix(control.suffix + '.stats')
    deadline = time.monotonic() + 5
    while time.monotonic() < deadline:
        if stats.exists() and 'reboots 1\n' in stats.read_text(encoding='ascii'):
            break
        time.sleep(0.02)
    else:
        raise AssertionError(stats.read_text(encoding='ascii') if stats.exists() else 'vdev did not report stats')
    assert setting(run, '0:0:16') == 4
    assert not run('config', 'diff', config, '--patch')['data']['has_changes']


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--cli', required=True)
    parser.add_argument('--vdev', required=True)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix='drivelink-config-cli-') as directory:
        root = Path(directory)
        unused = 'tcp://127.0.0.1:1'
        rejected = command(args, unused, 'config', 'apply', root / 'missing.yaml', '--no-save', '--reboot', code=2)
        assert '--no-save and --reboot' in rejected['error'], rejected
        for flags in [('--wait',), ('--reboot', '--wait-timeout-ms', '3'), ('--patch', '--patch')]:
            command(args, unused, 'config', 'apply', root / 'missing.yaml', *flags, code=2)
        for verb in ('export', 'schema', 'validate', 'diff'):
            rejected = command(args, unused, 'config', verb, root / 'missing.yaml', agent_lease=True, code=2)
            assert '--lease only applies to config apply' in rejected['error'], rejected
        for transport in (False, True) if sys.platform.startswith('linux') else (False,):
            with vdev(args, root / ('pty' if transport else 'layout'), pty=transport) as endpoint:
                layout_workflow(lambda *words, **kw: command(args, endpoint, *words, **kw), root)
        with vdev(args, root / 'guards', '--link-trial-ms', '15000') as endpoint:
            guard_workflow(lambda *words, **kw: command(args, endpoint, *words, **kw), root)
        for workflow in (status_rates, pending_replacement, verify_reboot_failure):
            with vdev(args, root / workflow.__name__) as endpoint:
                workflow(lambda *words, **kw: command(args, endpoint, *words, **kw), root)
        control = root / 'control.txt'
        with vdev(args, root / 'timeout', '--scenario-file', str(control)) as endpoint:
            reboot_timeout(lambda *words, **kw: command(args, endpoint, *words, **kw), root, control)
    print('PASS config CLI file, layout, guard, rollback and reboot checks')


if __name__ == '__main__':
    main()
