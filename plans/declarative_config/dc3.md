# DC3 — Declarative config commands

Add `drivelink-cli config export`, `schema`, `validate`, `diff`, and `apply` so users can reconcile a YAML or JSON file with a connected device. The base is `origin/declarative_config` at `01650eb`, which includes DC2. See [the design](plan.md) for the full command and safety contracts.

Approved in the implementation chat.

## CLI and output

- Add the commands to `host/cli/src/main.cpp`. Put the command arguments and workflow in `config_command.hpp` and `config_command.cpp` beside it, with structured output in `format.hpp` and `format.cpp`. Update `host/cli/CMakeLists.txt` to link `drivelink_config_yaml` into the CLI. Use `DeviceModel` for snapshots, `drivelink/config.hpp` for config operations, and `drivelink/config_yaml.hpp` for file and schema handling.
- Check command arguments and parse input files before connecting. Preserve full and patch modes, reset defaults, and the device ID guard as specified for each subcommand. Emit YAML or JSON Schema to stdout or the requested file. With `--json`, emit a single CLI envelope. Include `data.yaml` and the structured `data.config` for export, and the structured schema for `config schema`.
- Use `validateConfig` for path-qualified validation issues and `planConfig` for the structured diff. Diff reports layout and param changes, `has_changes`, `reboot_required`, and applicable apply guards from fresh device state and any agent lease holder. A valid diff exits 0 even with changes or a reported guard. Validation errors exit 2.
- Call `applyConfig` for device guards, discard, operation ordering, SAVE, rollback, and same-boot verification. Expose the executed plan's diff and reboot requirement in `ConfigApplyResult` in `host/libdrivelink/include/drivelink/config.hpp` and populate them in `host/libdrivelink/src/config_apply.cpp`. That plan uses the refreshed baseline after `--discard-pending`. Report accepted operations, save and reboot status, verification, diagnostics, rollback and any uncertain outcome. Preserve the CLI's exit codes and device `result` and `detail`.
- Through `drivelink-agent`, compare `agentClients` with the session's client ID before the first config write. Refuse `Busy/LeaseRequired` if another client holds the lease and `--lease` was omitted. An explicit `--lease` uses the existing lease contract after argument and link preflight. The lease check describes a point in time. If ownership changes during apply, report the device refusal and actual rollback result.

## Reboot and verification

- The user chose to guard both cases. Reject `--no-save --reboot` as a usage error (exit 2) before opening a connection. If running and pending serial link settings differ or a link trial is active, refuse `config apply --reboot` before any config mutation (exit 5) and point to the existing link workflow. Follow the same rule with `--discard-pending`. Use `linkState` for the preflight and check again before sending REBOOT.
- Send REBOOT once after a successful saved apply that staged a reboot-required change. A previous pending reboot or a live-only change does not trigger this apply's reboot. Without `--wait`, return after the reply and report whether REBOOT was accepted. Preserve uncertainty if its outcome cannot be established.
- With `--wait`, bound boot detection and reconnect by `--wait-timeout-ms`. Use the existing endpoint, baud, and agent connection options. Keep the current agent session and lease if it survives Boot. If the link closes, reconnect for verification without taking the lease again. Check the device ID before verifying. On a surviving session, use the boot generation. After reconnect, require the pending reboot flag to clear and verify the saved config on the new connection.
- After boot, reload the model and run `verifyConfig` against the original config and options. Residual changes or a configured instance failing to reach `Running` exit 5. Report newly active diagnostics and distinguish a reconnect timeout (exit 4) from a verification refusal. Report failures after SAVE with the saved status so users can see what reached the device.

## Tests and docs

- Register `host/test/config_cli_integration.py` in `host/test/CMakeLists.txt`. Use real-core vdev over TCP on Windows and Linux, plus Linux PTY. Cover export, edit, validate, diff, apply with `--reboot --wait`, and zero changes on the next diff. Include file and JSON output, schema validation against exported data (`jsonschema` when available, structural checks otherwise), live-only changes, limit changes, patch, and reset defaults.
- Test Armed and dirty guards, `--discard-pending`, ID mismatch and override, rejected `link.*` and out-of-range values, firmware pin refusal and rollback, and both reboot guards. Verify no mutation on preflight refusal. Exercise a lost or unanswered reboot and verify REBOOT is sent at most once. Keep the existing CLI golden and replay fixtures.
- Extend `host/agent/test/agent_integration.py` with config apply using `--device`, `--token` and `--lease`. Hold the lease from another client and verify config apply without `--lease` refuses before even a live write. Cover post-reboot verification through the agent.
- Update the CLI and library READMEs and the guide CLI reference. Add `guide/src/content/docs/pc/config.mdx`, register it in `guide/astro.config.mjs`, and update the guide's page inventory test. Show the workflow, editor schema setup, board-specific parameters, link exclusion, and reboot rules.

## Checks and handoff

- Run `python tools/validate.py quick`, `python tools/validate.py --only host-linux agent ros deb installer guide`, and `git diff --check`. Require zero build warnings. Record any checks the local environment cannot run and identify those left to CI.
- Follow [bench instructions](../../docs/bench.md) on a clean, disarmed bare board with no pending reboot and a loops-only or mock-only layout. Export a backup with all params and the device ID. Apply a mock-only layout change, reboot and wait, then verify the diff is empty. Restore the backup, confirm the running layout and config match it, and log the run. Defer with a command and pass criteria if the board or safe test prerequisites are unavailable. Ask before driving output pins.
- Update [status.md](status.md) with the DC3 PR and its checks. Leave a short handoff for the promotion PR. Open the DC3 PR targeting `declarative_config`.
