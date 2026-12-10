# DriveLink HIL pytest harness

`host/test/hil/` runs the same test suite against `drivelink-vdev` in CI and
against physical hardware on the bench (`--target vdev|bench`).

## Descriptor conformance

`test_conformance.py` works through every non-builtin module type that
`drivelink-cli types` lists. `types` lists the whole `kTypeTable`;
registration only shows at `add`, which refuses an unregistered type with
`UnknownType`. For each type the suite:
- adds any `ref` companions it needs;
- checks defaults, parameter bounds and clamping, wire refusals (`ReadOnly`,
  `GpioNotAllowed`, `BadRef`), persistence across `save` + `reboot`, and
  live parameter sweeps;
- runs its 0-arg actions;
- removes the layout again.

- `test_conformance_pinless` covers every registered type on `vdev` and all
  non-excluded pinless types on `bench`.
- `test_conformance_gpio` covers local GPIO types on `bench`, drawing pins from
  `harness.unconnected` under the `pool` guard. It defers when any GPIO type
  is short of pins.

The tables in `_conformance.py`:

| Table | Holds |
|---|---|
| `BENCH_EXCLUSIONS` | Types skipped on a bare bench (`imu.bno055`, `link.aux` and `*.aux_*`), with reasons |
| `EXPECTED_UNREGISTERED` | Types each target doesn't register. `check_accounting()` fails on any other `UnknownType`, and on any hostable type the summary doesn't account for exactly once |
| `ACTION_POLICY` | Every 0-arg action without a blob: `Run` (Ok plus the listed refusals) or `Skip` with a reason. An unclassified action fails before any change |

Every instance a run may add is planned before the recovery record is
written, so a killed run can be restored from that record.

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
