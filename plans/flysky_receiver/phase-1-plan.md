# FlySky receiver Phase 1 · i-BUS decoder and sample logic

**Status** · Approved by the user on 2026-11-29

Phase 1 implements the pure C++ decoder and sample state from the
[approved requirements](requirements.md) and the
[implementation plan](implementation-plan.md). The phase starts at
`f4fba26` from `origin/codex/flysky-receiver` and has no prerequisite PR.

## Decoder

- Accept arbitrarily split byte chunks and use a fixed-size frame buffer.
  Recognize the 32-byte channel frame by length byte `0x20` and command byte
  `0x40`. Require the final little-endian checksum to equal `0xffff` minus
  the sum of the preceding 30 bytes. Use the existing DriveLink byte reader
  for little-endian fields.
- Decode the first ten channel slots in receiver order. Each channel uses the
  low 12 bits of its little-endian slot and keeps its decoded integer value.
  Include every slot in checksum validation. Use independent DriveLink code
  and use the linked implementations as frame format references.
  [Betaflight channel decoding](https://github.com/betaflight/betaflight/blob/master/src/main/rx/ibus.c),
  [Betaflight checksum](https://github.com/betaflight/betaflight/blob/master/src/main/telemetry/ibus_shared.c),
  [IBusBM channel frame example](https://github.com/bmellink/IBusBM/blob/master/src/IBusBM.cpp)
- Consume a valid frame as a unit. After a rejected candidate, retain the
  suffix beginning at the next possible header, including an incomplete
  header at the end. This lets the decoder recover when the start of a valid
  frame falls inside a truncated or corrupt candidate. Bound the work per byte
  by the frame size. Expose a parser reset for a caller that detects a gap in
  input, such as a UART overrun.

## Sample state and decisions for approval

- Build all ten raw and normalized pairs from the same accepted frame, then
  replace the sample and timestamp together. Use caller-supplied monotonic
  microseconds. Age starts at zero when the frame completes. Waiting state
  exposes neither channel values nor frame age.
- Default each channel to minimum 1000, center 1500, and maximum 2000. Scale
  each side of center separately and clamp the normalized result to
  `[-1.0, +1.0]`. Validate the channel and the full
  `minimum < center < maximum` edit before storing it. Apply an accepted
  calibration to the next valid frame so a retained sample keeps the values
  published with its timestamp.
- Default the timeout to 100 ms. A sample is fresh while its age is below the
  configured timeout and stale at equality or later. Evaluate timeout edits
  against the retained frame's age immediately. Shortening the timeout can
  make the sample stale, and lengthening it can make the same sample fresh
  again. Timeout edits and parser resets leave the frame timestamp and sample
  values intact. The next valid frame replaces the values and resets the age.

## Affected areas

- Put the pure sources, headers, and component README under
  `firmware/components/mod_flysky_receiver/`. Document the decoder input,
  timestamp and reset contracts, and calibration and freshness behavior.
- Add a doctest suite under `firmware/test/native/tests/` and list the pure
  sources, includes and suite in `firmware/test/native/CMakeLists.txt`.
  Phase 2 adds the ESP-IDF component build and registration, UART backend,
  DriveLink descriptors and saved settings. Phase 5 verifies the frame
  assumptions on the physical FS-iA10B.

## Validation and completion

- Test a known byte fixture and distinct values for all ten channels. Cover
  every split point, back-to-back frames, leading noise, header bytes inside
  a valid payload, invalid length, invalid command, invalid checksum,
  truncation, resynchronization, and reset with a pending partial frame.
  Check that rejected input preserves the last full sample and its timestamp.
- Test default endpoints and center, an asymmetric calibration, both clamp
  limits, channel isolation, and invalid edits. Check that an accepted edit
  takes effect on the next valid frame.
- Use supplied timestamps to test waiting, age zero, the instant before
  timeout, exact expiry, retention while stale, timeout edits, and recovery.
  Verify that both the channel pairs and timestamp are replaced on recovery.
- Run `python tools/validate.py --only gen native fw fw-nolog` before the PR.
  Confirm the new cases execute through the existing native test target and
  the firmware builds are warning-free. Phase 1 has no device behavior to
  exercise on the bench. [Validation rules](../../docs/development.md#checks-before-a-pr)
- Include the approved plan and validation results in the PR with head
  `codex/flysky-receiver-phase-1` and base `codex/flysky-receiver`.
