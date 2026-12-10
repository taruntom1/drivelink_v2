# M2a — Shared FreeRTOS backend, host link and identity

Next: Done. M2a is in review in [#226](https://github.com/drivelinkorg/drivelink_v2/pull/226).

M1 merged in [#225](https://github.com/drivelinkorg/drivelink_v2/pull/225).
M2a prepares the S3 firmware to support another target with the same OS
and link code. Estimate 2,700–3,500 edited lines, excluding generated files
and unchanged moves. Difficulty 8, importance 9. M2b is estimated at
1,800–2,600 edited lines, difficulty 7, importance 9.

## Agreed decisions

- Run M2 as two PRs. M2a covers `core_os`, the link and identity. M2b covers
  SPI/I2C, HAL and other module backends, and the remaining CMake and header
  cleanup. M2b starts after M2a merges.
- The shared link owns the RX and TX workers (D-79). Transport adapters
  provide byte I/O, receive events and transmit drain. ESP32-S3 v12 wire
  fields, Kconfig defaults, startup order and safety behavior stay stable.
- The user approved the implementation plan and explicitly requested
  starting M2a on 2026-12-10.

## Checklist

- [x] Extract the shared FreeRTOS tasks, mutex, event and queue code under
  `firmware/components/core_os/`. Move IDF-specific OS backends under
  `firmware/platforms/esp_idf/`. Preserve task affinity, stack sizing and
  reporting in bytes, timer fences, watchdog and bounded waits. Verify the
  native `core_os` suite and main and aux S3 builds.
- [x] Add `firmware/components/link/` and the IDF UART transport. Keep the
  link's RTOS and clock dependency below the diagnostic sink and give the
  standalone HIL app the same link code. Use native fake transport tests
  for partial frames, callback unregister and self-removal, command pool
  and stream backpressure, timestamps, drain and partial startup cleanup.
  Build `fw-s3-hil-app` as soon as the adapter is wired.
- [x] Update `CoreLink`, the diagnostic reporter and S3 startup. Move the
  MAC and build ID reads behind a platform source. Check fast DISARM,
  descriptor and identity output, wait-for-drain before OTA reboot, and
  the TX timestamp immediately before writing. Build `fw-s3` and `fw-nolog`.
- [x] Update affected paths for validation and HIL selection, the
  component READMEs and build instructions. Run `quick`, `fw-s3`,
  `fw-nolog`, `fw-s3-hil-app` and `aux-s3` on Windows at zero warnings.
- [x] Run the bare suite and `--suite nightly --only test_uart_comm`
  under the shared bench lock. Follow the [bench rules](../../docs/bench.md)
  for any pin work. Verify the normal image, restored layout and disarm.
  Log results or record the blocker, pass criteria and later phase.
- [x] Record the handoff and open a draft PR into `main`. CI is the merge
  gate. Include local Windows and bench evidence in the PR.

## References verified during planning

- ESP-IDF FreeRTOS uses bytes for task stack size and high-water reporting.
  Vanilla FreeRTOS uses words. Keep this conversion and affinity in the
  platform hook. [ESP-IDF 5.5.2 FreeRTOS reference](https://docs.espressif.com/projects/esp-idf/en/v5.5.2/esp32s3/api-reference/system/freertos_idf.html)
- The S3 UART event queue carries wake and error events. TX drain uses the
  driver's `uart_wait_tx_done` after all command buffers have been returned.
  [ESP-IDF 5.5.2 UART reference](https://docs.espressif.com/projects/esp-idf/en/v5.5.2/esp32s3/api-reference/peripherals/uart.html)

## Evidence

- Windows `native`, `fw-s3` and `aux-s3` passed for the FreeRTOS backend
  extraction. The native suite checks fixed FIFO order and full-queue refusal.
- The standalone UART HIL app built against the shared link. Normal and
  no-log S3 builds passed after migrating the firmware. The native link
  tests passed with partial-frame recovery, callback lifecycle, TX priority
  and backpressure, transmit drain, timestamp CRC and startup failure coverage.
- Windows `quick`, `fw-s3`, `fw-nolog`, `fw-s3-hil-app` and `aux-s3`
  passed on the inputs at `29b00b3`. The initial `gen` run failed during
  Git initialization in temporary test repositories. It passed after
  removing the chat's Git configuration overrides from the test process.
  The no-log app also omitted both the shared link and IDF UART log strings.
- At `29b00b3`, the COM3 bare suite passed 22 cases and the standalone
  UART campaign passed 22. Both restored the normal image and saved layout,
  verified disarm, and verified that the normal build refused the bench
  crash command. The bare suite recorded 1,608 B minimum free stack and 219
  time samples with zero timeouts. These runs used the existing M1 Windows
  CLI and probes. See the [hardware log](../hardware-log.md).
- The explicit-image OTA case stays in M4c. Its criteria are confirmation,
  interruption and rollback with the saved layout preserved.
