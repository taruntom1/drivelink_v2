# Bench library

Import `bench` from smoke scripts under `host/test`. They run directly with
Python. CTest runs the offline library tests as `host-bench-lib`, or run
`python -m unittest discover -s bench/tests -t .` from `host/test`.

| Module | Contract |
|---|---|
| `cli` | `Device` runs the shipped CLI in UTF-8 and defaults to a 30 s timeout. `frames` unwraps NDJSON and `run_json` returns the envelopes. `CliError` retains the command, exit code, envelope and stderr tail. `connect` retries only exit codes 3 and 4 and the device-reboot error on exit 6. `reboot` optionally saves, issues REBOOT once and polls INFO by default. `outcome` returns the exit code and envelope of a command that may be refused (exit 0 or 5), retrying only rejections that guarantee no effect. OTA selects `ota-status`. |
| `endpoints` | `as_endpoint` prefixes a bare port with `serial://`. `is_vdev` reads the firmware marker, which also identifies a serial PTY. `find_port` looks up a USB serial number via pyserial, returns the unique port or `None` and raises on ambiguity. |
| `wait` | `wait_until` returns the first truthy value from a predicate. An expired poll raises with the supplied label. |
| `vdev` | `Vdev` starts an isolated process and returns its TCP or PTY endpoint after READY. `restart` uses the same state directory with the supplied launch flags. Leaving the context stops the child and releases any state directory it created. |
| `layout` | `preflight` captures the device ID, original instances and values. Record temporary modules as `(type, label)` pairs before entering `preserve_layout`. Use `extra_refs` for settings on original instances and `pending_refs` for values that require a reboot. Restore disarms the device, discards pending changes, removes temporary modules and verifies pending state before SAVE. It reboots and verifies the original layout, settings and disarmed state. |
| `console` | `open_console` sets DTR and RTS inactive before opening (used for the aux devkit console). `capture` closes the console before returning decoded text. It stops at the duration or event, and optionally streams the original bytes to a new file. Only physical aux console capture and USB port discovery require pyserial. |
| `stacks` | `parse` keeps each task's minimum free bytes across all stack marks. `require_free` requires more than 1,024 bytes by default and identifies missing or low tasks. |
| `evidence` | `write_json` writes UTF-8 to a temporary file beside the destination and replaces the destination on success. `read_json` reads the complete report. |
| `inventory` | `load_inventory` parses and validates `bench.local.toml` (template in [bench.example.toml](../../../docs/bench.example.toml)), computes its SHA-256, resolves USB serial ports via `endpoints.find_port`, and exposes tag, harness-role and power checks. |
| `lock` | `BenchLock` uses the primary Git checkout’s `build/hil/bench.lock` or an absolute override. It serializes changes to the owner record, verifies runner delegation by the private token and a live owner, and takes over only a provably stale owner. `require_bench_access` (called by `preflight` on a physical serial board and by `bench_fw.py` flashes) refuses while another live process owns the bench or a recovery is pending. |

Treat a timed-out mutation or malformed response as an uncertain outcome.
Automatic retries are limited to explicit rejections that guarantee the request
had no effect. A readiness poll repeats only a read. Use device timestamps and
loop counters for timing assertions. Host timestamps bound waits.

Use the layout guard around the stimulus so cleanup runs before the original
failure propagates. For a physical serial target, the guard writes a new
recovery record before mutation and retains it until verification passes.
The default path is `build/bench-recovery-<device-id>.json`. A vdev can use
the same guard without a record. An existing record blocks another run at
that path. Follow the printed `aux_bus_bench.py --restore` command to recover
the recorded device. For pin approval, follow the [bench instructions](../../../docs/bench.md).
