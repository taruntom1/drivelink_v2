# FlySky receiver Phase 2 · ESP32-S3 UART and receiver module

**Status** · Approved by the user on 2026-11-29

Phase 2 starts from integration commit `4d658f6`. The decoder and sample
state from [Phase 1 PR #139](https://github.com/taruntom1/drivelink_v2/pull/139)
are merged. This phase adds the ESP32-S3 module described in the
[requirements](requirements.md) and [implementation plan](implementation-plan.md).

## Module and settings

- Register `receiver.flysky` with the ESP32-S3 module registry. Allow one
  running instance on a non-real-time loop. Document setup on the factory
  `sensor` loop at 100 Hz. Adding the module is an opt-in layout change.
- Add a descriptor for ten `u16` raw signals, ten `f32` normalized signals,
  and `sample.present`, `sample.fresh`, and `sample.age_us`. Clients use
  `sample.present` to decide when the channel values and age are available.
  Publish the latest accepted frame as one owning-loop update, before
  subscription sampling. Keep the channel values at expiry and saturate
  age to the `u32` signal range. Use the device's monotonic microsecond clock
  and document that a frame is timestamped when its RX chunk is read.
- Add saved `uart.port` and `uart.rx_pin` settings that take effect after
  Save and reboot. Propose UART1 as the default for the standard build and
  require explicit selection of an allowed RX GPIO. Make `timeout_ms` a live,
  saved parameter with a proposed range of 1–60,000 ms and the approved
  default of 100 ms. Freshness changes at the first owning-loop tick at or
  past expiry. Document the effect of loop cadence and expected frame cadence
  on useful timeout settings.
- Add a paused `calibration_set` action taking channel (1–10), minimum,
  center and maximum. Validate the entire request, then submit one existing
  core parameter transaction for that channel's center and two positive
  endpoint distances. Propose a center of 0–4095 and distances of 1–4095 raw
  counts. A generic client reads the three saved values and subtracts or
  adds the corresponding distance to recover each endpoint. The same
  bounds apply to the action and parameter edits. Positive distances keep
  every representable calibration ordered, even through generic SET. Use
  Save for persistence and apply the calibration to the next valid frame.
- Define the type and diagnostics in `protocol/defs/` and run the generator.
  Use the existing descriptor, subscription, parameter, action and Save
  formats. The new definitions change the descriptor hash, so update the
  CLI golden fixture and verify discovery using the generic host. Leave the
  virtual source and receiver smoke script to Phase 3, and the panel to Phase 4.

## UART ownership and receive path

- Keep the module and its bindings in portable C++ and use a small byte-source
  interface so the native tests and Phase 3 can drive the same module. Bind
  settings, signals and actions before acquiring hardware. Use the core's
  GPIO policy and layout claims. Reject a missing pin, a second receiver, a
  UART reserved by the firmware link or configured UART console, and any
  UART with an installed driver. Claim receiver ownership atomically during
  setup. Release resources on each failure path and when the instance stops.
  Report startup failures through the module's `InitFailed` code and keep the
  core's existing handling of failed instances.
- Use a receive-only 115200 baud, 8N1 ESP-IDF backend. Give each tick one
  zero-timeout read, a proposed 256-byte maximum and a fixed UART event
  budget. Detect FIFO/ring overflow, an event backlog that can hide an
  overflow, and byte backlog over the read budget. On loss, reset the
  decoder, discard suspect input with bounded nonblocking work, and resume
  decoding at a clean boundary. Keep the last accepted values and their
  timestamp while recovering. Count receive loss through diagnostics.
- Check the receiver object, driver buffers, queue and driver overhead
  against `core::kModuleRamBytes`. If the allowance is too small, update the
  RAM estimate and confirm existing factory layouts still fit. Use device
  timestamps and loop diagnostics to check the 100 Hz configuration on the
  board. Confirm the operating settings under receiver traffic in Phase 5.

## Affected areas

- `firmware/components/mod_flysky_receiver/` for the portable module, IDF
  backend, component build and README covering wiring, ownership, settings,
  timing and freshness. `firmware/main/` for registration and the dependency.
- `protocol/defs/`, generated protocol headers and documentation, and the
  host CLI descriptor-hash fixture. Core RAM estimation if measurements
  require an adjustment.
- `firmware/test/native/` for fake-backend tests and their build registration.
  Use the existing hardware checklist for deferred checks and the hardware
  log for actual runs.

## Validation and completion

- Native tests exercise registration, loop placement, missing/forbidden or
  conflicting GPIOs, reserved/in-use UARTs, duplicate instances, and startup
  failure with resource release and retry. Verify waiting, coherent channel
  updates, expiry and recovery, including a discontinuity during a split
  frame. Check that invalid calibration keeps the previous values and that
  valid calibration and timeout survive Save and a newly constructed core.
- Run `python tools/validate.py quick` and the normal and no-console firmware
  checks with zero warnings. Include `fw-hil-app` if the shared UART build or
  config is touched. List local results and any checks left to CI in the PR.
- On the bare board, follow the bench procedure and preserve the existing
  image and saved layout. Check generic discovery, add/configure/Save/reboot,
  waiting without i-BUS data, rejected configurations and startup failure.
  Use device loop timing and stack high-water marks to check the receiver's
  effect at 100 Hz. Restore and verify the bench configuration. If the board
  is unavailable, record the deferred checks and pass criteria. Leave
  timing under real i-BUS traffic and the transmitter-loss check for Phase 5.
- Phase 2 is ready for review when the module builds and registers, the
  configuration and ownership tests pass, and applicable bench checks are
  logged or explicitly deferred. Open the PR against `codex/flysky-receiver`
  after phase approval and validation.
