# M4b2 — Aux link v3 and explicit units

Next: Review [draft PR #234](https://github.com/drivelinkorg/drivelink_v2/pull/234).

One PR into `multi_controller-v13`, estimated at 2,700–3,800 added
and removed lines excluding generated files. Branch from M4b1 (#233).

- [x] Replace the HELLO pin table with the little-endian board ID and hash.
  Add the class-specific CONFIGURE units, including the S3 servo timer.
  Bump the aux frame version to 3. Test exact bytes, round trips,
  truncation, an old-version frame and the 277-byte maximum request.
- [x] Switch aux common and the S3 target to generated `hwcaps` boards
  and explicit claims. Remove automatic allocation. Test valid requests
  and refusal of missing, conflicting and unsafe claims. Build both S3
  aux targets.
- [x] Add explicit unit parameters and remote pin requirements to the
  four aux types. Use the board reported by HELLO to validate each node
  before CONFIGURE. Unknown IDs and hash mismatches allow zero-channel
  diagnostics while requested channels stay unavailable. Test identity
  changes, the arm interlock and separation of resource claims by node.
- [x] Update vdev, host and bench layouts and protocol and component
  documentation. Regenerate outputs and verify explicit units in simulation.
- [x] Run the selected local checks and `quick`. Run the inherited S3
  bench cases and the disarmed Phase 7 SPI and I2C smoke if the boards and
  approval are available. Record run or deferred criteria, publish the
  handoff and open a draft PR into `multi_controller-v13`.

The software gate includes `gen`, `native`, `aux-native`, `fw-s3`,
`fw-s3-hil-app`, `fw-nolog`, `aux-s3`, `host-win` and `hil-unit`,
with `agent`, `ros` and `host-linux` as the PC allows. CI selects jobs
by changed paths. On the bench, the pair must reach clean steady exchange,
recover after reset and drive unloaded servo pads as expected, with over
1 KiB free on both aux stacks. If the pair is unavailable, carry its
checks to M4 promotion.

## Results

- Passed `quick` (`gen`, `native`, `aux-native`, `hil-unit`, `host-win`).
  `host-linux`, `agent` and `ros` also passed locally. The local S3 gates
  `fw-s3`, `fw-nolog`, `fw-s3-hil-app` and `aux-s3` passed.
- The main S3 passed 27 bare-bench and 22 UART cases and the ROM loader
  check. The saved layout and normal image were restored, disarmed.
  See the [hardware log](../hardware-log.md).
- The [two-devkit smoke](../hardware-checklist.md#m4b2-aux-link-v3-on-the-devkit-pair)
  moves to M4 promote. COM5 was absent.
