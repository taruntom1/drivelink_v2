# FlySky Receiver V1 Implementation Plan

Implement the [approved requirements](requirements.md) in five phases. The
virtual device host check gates the dedicated panel. Physical receiver checks
can start as soon as the firmware is ready and are required for final sign-off.

| Phase | Deliverable | Completion check |
| --- | --- | --- |
| 1 | Pure i-BUS decoder and sample logic | Native tests pass using synthetic frames. |
| 2 | ESP32-S3 UART backend and receiver module | The module builds, registers, and passes configuration and ownership tests. |
| 3 | Virtual device and generic host smoke test | The CLI proves discovery, streaming, freshness, calibration, and persistence. |
| 4 | Dedicated receiver panel | The panel passes GUI checks against the virtual device. |
| 5 | FS-iA10B bench sign-off | The actual receiver passes bench checks and the full validation gate passes. |

## Phase planning and approval

Start each phase by inspecting the current integration branch and drafting
`plans/flysky_receiver/phase-N-plan.md` on the phase branch. Include the
proposed changes, affected areas, open decisions, validation, and completion
checks. Present the plan to the user and wait for their explicit approval.
Record that approval before implementing the phase. If the scope changes
materially, revise the plan and get approval for the new scope.

Include the approved phase plan in that phase's PR to
`codex/flysky-receiver`. A new session can resume work under an existing
approved plan for the same scope.

## Phase 1 · Decoder and sample logic

- Implement the incremental i-BUS channel decoder in pure C++. Validate frame
  length, command, and checksum before replacing a sample. Publish the first
  10 decoded channels together. Use the existing receiver implementation as
  a format reference and check the assumptions on the FS-iA10B in phase 5.
  [Betaflight i-BUS decoder](https://github.com/betaflight/betaflight/blob/master/src/main/rx/ibus.c)
- Implement per-channel scaling, endpoint clamping, frame age, and the
  waiting, fresh, and stale states. Use a supplied monotonic time so tests
  exercise the exact expiry boundary without sleeps.
- Add native tests for split and back-to-back frames, noise, invalid frames,
  resynchronization, and coherent samples. Cover default and asymmetric
  calibration, invalid ordering, timeout changes, stale sample retention,
  and recovery.

## Phase 2 · ESP32-S3 module and UART backend

- Define the module, its 20 channel signals and sample status, the saved
  freshness timeout, and the calibration action in `protocol/defs/`. Add the
  module diagnostics and generate the headers and protocol documentation.
  Use existing DriveLink operations for discovery, subscriptions, and
  configuration. Update the descriptor-hash fixture if it changes.
  [Module checklist](../../docs/adding-a-module.md)
- Register one receiver instance for non-real-time loops. Run it on the
  factory sensor loop by default. Make UART selection and RX GPIO choice
  saved DriveLink settings that take effect on reboot. Use the core GPIO
  policy and claim the receiver UART through a bounded setup-time ownership
  path. Reject a UART reserved by the build or in use, a GPIO conflict, and
  a second receiver. Release the driver and claims on any partial failure.
- Read the RX-only UART with a zero-timeout read and a fixed per-tick work
  budget. Publish the latest valid frame as a coherent sample. Recover from
  buffer overruns or excessive backlog by resynchronizing before trusting
  fresh data. Document the supported sensor loop and timeout settings and
  measure timing using device timestamps. Check the module and driver memory
  against the core's per-module RAM estimate.
- Use a single paused calibration action with four scalar arguments for the
  channel, minimum, center, and maximum. Validate the entire edit, then
  update that channel's persisted center and two positive distances to its
  endpoints atomically. Use DriveLink's existing Save flow. Document the
  supported value bounds and how generic clients read the stored values.
- Report startup configuration or UART initialization errors through the
  standard `InitFailed` path. A running module starts in the waiting state
  until valid i-BUS data arrives. Document wiring, ownership, timing, and
  freshness in the component README. Check configuration failure and cleanup
  with a fake backend and run `python tools/validate.py quick`.

## Phase 3 · Virtual device and generic host verification

- Register the receiver with an opt-in synthetic byte source in `vdev`.
  Reuse the receiver's decoder, sample state, calibration action, and module
  descriptors. Feed a deterministic sequence that exercises all channels,
  malformed input, a pause in valid frames, and recovery.
- Add a host smoke script with a virtual mode and a physical-device mode.
  With the existing CLI, discover the module and subscribe to both forms of
  all 10 channels together with freshness. Verify channel order, sample
  coherence, the waiting and stale states, and recovery. Apply valid and
  invalid calibration edits, then verify the saved calibration and timeout
  after reboot.
- Use the passing virtual smoke run as the entry criterion for phase 4.

## Phase 4 · Dedicated receiver panel

- Register the panel by module type using the existing Qt panel mechanism.
  Display all 10 raw and normalized values, sample age, and waiting, fresh,
  or stale status. Keep stale values visible with their status and use the
  existing host connection and subscription lifecycle.
- Show and edit each channel's minimum, center, and maximum. Submit the
  agreed calibration action for that channel and use the existing Save flow.
  Show a rejected edit alongside the previously applied calibration.
- Verify values and state transitions against `vdev`. Check valid and
  invalid edits, Save and reload, and cleanup on disconnect or reboot.

## Phase 5 · Physical receiver verification and close-out

- Before connecting the signal, verify the FS-iA10B output pin and signal
  level, the available ESP32-S3 UART and GPIO, and a bound transmitter with
  all 10 channels enabled. Follow the [bench instructions](../../docs/bench.md)
  for the board. Stop and report a missing port or unresponsive board.
- With actuators disconnected, run the smoke script on the real receiver.
  Exercise all 10 channels, calibration, Save and reboot, receiver cable or
  power loss, and recovery. Record separately what happens to i-BUS frames
  and values when the transmitter is turned off and back on. Check the
  timeout, RX overruns, and worst sensor-loop tick at the supported settings.
  Compare the panel's readings and calibration against the generic host path.
- Track deferred hardware checks and pass criteria in
  [the hardware checklist](../hardware-checklist.md), and record actual runs in the
  [hardware log](../hardware-log.md). Restore the bench configuration after
  the run. Before a PR, run `python tools/validate.py full` and verify
  zero-warning builds. [Validation guide](../../docs/development.md)
