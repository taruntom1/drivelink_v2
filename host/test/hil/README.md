# DriveLink HIL pytest harness

`host/test/hil/` runs the same test suite against `drivelink-vdev` in CI and
against physical hardware on the bench (`--target vdev|bench`).

## Descriptor conformance

`test_conformance.py` discovers every registered non-builtin module type via
`drivelink-cli types`, auto-provisions any required `ref` companions, verifies
defaults, parameter bounds/clamping, wire refusals (`ReadOnly`, `GpioNotAllowed`,
`BadRef`), persistence across `save` + `reboot`, live parameter sweeps, 0-arg
no-blob actions, and layout removal:

- `test_conformance_pinless` covers all 12 registered types on `vdev` and all
  non-excluded pinless types on `bench`.
- `test_conformance_gpio` covers local GPIO types on `bench`, drawing pins from
  `harness.unconnected` under the `pool` guard.
- `BENCH_EXCLUSIONS` in `_conformance.py` records types skipped on a bare bench
  (`imu.bno055`, `link.aux`, and `*.aux_*`) along with their reasons.

## Options

| Option | Purpose |
|---|---|
| `--target vdev\|bench` | Select virtual device or physical bench (default `vdev`) |
| `--cli PATH` | Path to `drivelink-cli` |
| `--vdev PATH` | Path to `drivelink-vdev` (`vdev` target only) |
| `--probe-async PATH` | Optional path to `async_probe` |
| `--probe-link PATH` | Optional path to `link_probe` |
| `--inventory PATH` | Inventory TOML (default `bench.local.toml`; template at [bench.example.toml](../../../docs/bench.example.toml)) |
| `--image normal\|bench\|hil-app\|aux-spi\|aux-i2c` | Active image on the main board (default `normal`) |
| `--evidence DIR` | Directory for test evidence, `deferred.json` and `session.json` |
| `--confirm-pins` | Confirm bare-board pin driving on `--target bench` |
| `--allow-powered` | Permit `driver_supply = true` or `motor = true` (interactive TTY only) |
| `--lock-path PATH` | Absolute shared lock override, also read from `DRIVELINK_BENCH_LOCK` |
| `--ota-baseline PATH`, `--ota-candidate PATH` | Firmware images for bench OTA checks |

## Marker schema

Every HIL test must carry `@pytest.mark.hil(...)`:

```python
@pytest.mark.hil(
    needs=('bare',),
    image='normal',
    drives=('servo',),
    checklist=('S5-1-FUNCTION',),
    targets=('vdev', 'bench'),
)
```

Pool-only cases declare `pool=(required_count, eligible_gpio_tuple)`. They
take their pins from the intersection with `harness.unconnected`. The
runner's private lock and image options require the runner's live lock and
its private owner token.

On `--target bench`, a test whose equipment `needs`, active `--image`, harness
`drives` roles or `--confirm-pins` approval is absent is recorded as **deferred**
in the terminal `HIL deferred tests` summary and `deferred.json`, rather than
silently skipped.

## Running

```powershell
# Offline harness unit tests
python -m pytest -c host/test/hil/pytest.ini host/test/hil/tests -v

# Against vdev (also run as CTest `host-hil-vdev`)
python -m pytest -c host/test/hil/pytest.ini host/test/hil --ignore=host/test/hil/tests `
  --target vdev --cli <cli> --vdev <vdev> --probe-async <async_probe> --probe-link <link_probe>

# Against the bench board
python -m pytest -c host/test/hil/pytest.ini host/test/hil --ignore=host/test/hil/tests `
  --target bench --cli <cli> --evidence build/hil/manual-run -v
```
