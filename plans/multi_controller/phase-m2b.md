# M2b — ESP32-S3 platform split

Next: Done. M2b is in review in [#227](https://github.com/drivelinkorg/drivelink_v2/pull/227).

M2a merged in [#226](https://github.com/drivelinkorg/drivelink_v2/pull/226).
M2b keeps v12 wire behavior, ESP32-S3 timing, diagnostics and safety rules.
Estimate: 1,800–2,600 edited lines excluding generated files and unchanged
moves. Difficulty 7, importance 9.

## Agreed decisions

- The auxiliary bus and BNO055 use the same I2C master backend. They keep
  their own retry, recovery and timing policies. SPI has a separate interface.
- Move the ESP-IDF HALs as separate components, retaining their existing
  names and the auxiliary builds' existing dependency boundaries.
- Use the roadmap's bare-board and UART bench campaigns. Connected auxiliary
  and BNO055 runs are outside M2b.
- The user accepted the plan and explicitly requested implementation.

## Checklist

- [x] Extract the bus interfaces. Keep shared bus policy in `mod_bus`, move
  SDK calls into the ESP-IDF platform and migrate the BNO055 adapter. Preserve
  port claims, diagnostics, bounded I2C recovery and SPI DMA retirement.
  Native bus and IMU regressions and `fw-s3` passed on Windows.
- [x] Relocate the three HALs and module backends into `platforms/esp_idf`,
  preserving component names. Update main and aux project discovery and
  build both aux board variants. `fw-s3` and both `aux-s3` variants passed.
- [x] Remove ESP-IDF dependencies from shared headers, preserve v12 diagnostic
  codes and console settings, share CMake source lists across the IDF,
  native and vdev builds, and update validation paths and READMEs.
- [x] Run `quick`, `fw-s3`, `fw-nolog`, `fw-s3-hil-app` and `aux-s3` on
  Windows, with zero build warnings. CI is the merge gate.
- [x] Run the bare suite and `--suite nightly --only test_uart_comm` under
  the shared lock. Verify the normal firmware, saved layout and disarm.
  Log results or record blockers and deferred pass criteria.
- [x] Record the handoff and open a draft PR into `main` with the
  validation results and remaining CI and bench checks.

## Validation

- At `bc05c43`, Windows `quick`, `fw-s3`, `fw-nolog`, `fw-s3-hil-app`,
  and `aux-s3` passed, including both aux variants. The quick retry cleared
  the inherited Git config count in the validation process only. The
  no-console binary omits the NVS startup diagnostic text.
- Bare run `20261210-132750-bc05c43` passed 22 cases, with the explicit-image
  OTA case deferred to M4c. Minimum free stack was 1,608 B.
- UART run `20261210-134111-bc05c43` passed all 22 cases. Both runs verified
  normal firmware, saved layout restoration, disarm and rejection of the
  bench crash command. See the [hardware log](../hardware-log.md).
- Connected auxiliary and BNO055 checks are deferred to the sessions in the
  [M2b hardware checklist](../hardware-checklist.md#m2b-relocated-bus-backends).
- The review fixes passed Windows `quick` (including the affected-path
  regressions and the native SPI and I2C module tests) and `--only aux-s3`
  for both aux board variants. The selected GitHub CI checks are the merge gate.
