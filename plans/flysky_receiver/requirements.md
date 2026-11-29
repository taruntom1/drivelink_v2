# FlySky Receiver V1 Requirements

**Status** · Approved

DriveLink will read the FlySky FS-iA10B receiver's i-BUS channel output and
publish the values to the host. The module provides telemetry. [FS-iA10B receiver
manual](https://www.horizonhobby.com/on/demandware.static/Sites-horizon-us-Site/Sites-horizon-master/default/Manuals/FSY004-Manual.pdf)

## Channel signals and calibration

- Publish channels 1–10 in receiver order through DriveLink's existing signal
  and subscription interfaces. Publish one raw i-BUS integer and one
  normalized value per channel. All 10 channel pairs in a sample come from the
  same valid frame. [DriveLink module guide](../../docs/adding-a-module.md)
- Give each channel its own saved minimum, center, and maximum. Default to
  `1000 → −1.0`, `1500 → 0.0`, and `2000 → +1.0`.
- Scale linearly from minimum to center and from center to maximum. Clamp the
  normalized result to `−1.0…+1.0` and publish the raw integer unchanged.
- Require `minimum < center < maximum` for each channel before applying its
  calibration. An invalid edit must leave the previous valid calibration usable.

## Sample freshness

- Publish whether a valid sample has ever arrived, whether it is fresh, and
  the age of the last valid frame. Before the first valid frame, channel values
  and frame age are unavailable to the operator.
- Make the timeout configurable and saved per receiver instance. The default
  is **100 ms**. At the timeout, mark the sample stale and keep its last raw
  and normalized values. The next valid frame refreshes the sample.
- Incomplete or invalid frames leave the last sample and its timestamp intact.
- Freshness measures the i-BUS stream. If the receiver continues to send valid
  frames after losing its radio link, those frames still update the sample and
  its age. Document the observed behavior of the bench transmitter and receiver
  during radio loss and recovery.

## Host tools and receiver panel

- The existing host tools provide access to the channel values, freshness, and
  settings through the module descriptors.
- Add a dedicated DriveLink receiver panel in one of the final implementation
  phases, after the generic host path is verified. Show all 10 channels with
  live raw and normalized values, sample age, and a clear waiting, fresh, or
  stale state. Provide controls to edit and save each channel's minimum,
  center, and maximum.

## Acceptance checks

- On the bench, use an FS-iA10B and a compatible transmitter configured to
  exercise all 10 channels. Verify receiver signal levels and select an
  available ESP32-S3 UART input before connecting the signal.
- Move sticks and switches to verify channel order and live host updates.
  Verify the default scale, one asymmetric per-channel calibration, clamping,
  invalid-setting handling, and persistence of calibration and timeout after
  save and reboot.
- Check startup without samples, rejection of malformed data, expiry at the
  configured timeout, retention of the stale sample, and automatic recovery
  after valid frames resume. Record the output when the transmitter is turned
  off and back on, with actuators disconnected.
- Verify the generic host path before checking the dedicated panel. Confirm
  the panel shows the same values and freshness and saves valid calibration
  changes.
