# M7a — STM32H723 runtime and USB bring-up

Next: M7a is complete for review. Use the hardware checklist for deferred bench verification.

M7a lands independently before storage and full Core. The first-party size
estimate is 3,000–4,000 lines with tests and docs. Outputs stay bare-board only.

## Decisions

- Split M7 into M7a (runtime and USB), M7b (NOR, KV, timers and watchdog
  supervision), and M7c (Core, mocks, DISARM, discovery and qualification).
- Reuse the production time handler in S3 and H723 firmware in M7a.
- After three consecutive early failures, the loader holds in LED recovery
  with the fault record retained. NRST retries and long K1 enters ROM DFU.
- Start software IWDG immediately before app launch, after the loader has
  handled DFU and recovery. Mark startup healthy without a USB host.
- Separate default-off early-fault and early-hang bench builds.
- Use shared private test VID:PID 1209:0010 and the full UID as USB serial.
  Warn about collisions and require a permanent VID:PID before packaging.
- The shared Link isolates USB connections. Reset, suspend and detach
  invalidate old RX, queued responses and streams. DTR is ignored.
- Require protocol semantics, reconnect behavior and 100 consecutive idle
  pings on the H723. Record baseline latency. Apply the 2 ms clock model
  limits with telemetry and capture in M7c.

## Checklist

- [x] Add the versioned SRAM4 startup guard, preserve the crash record and
  start IWDG before launch. Cover reset decisions in native tests.
- [x] Add the shared FreeRTOS adapters, AXI SRAM allocation and TIM6/DWT
  monotonic clock. Test clock arithmetic and check the application map.
- [x] Extract the time responder and isolate Link traffic across sessions.
  Extend native Link tests and run the S3 regressions.
- [x] Vendor TinyUSB 0.21.0. Add H723 full-speed CDC, UID identity, bounded
  transport and reset/suspend observation. Build both target images.
- [x] Add default-off bench injection builds and the direct protocol smoke.
  Validate tooling on Windows.
- [x] Run software validation and record deferred bench checks.

## Gate

Iterate with gen, native, fw-h723, fw-s3, fw-s3-hil-app and applicable
auxiliary checks. Run quick before pushing. CI runs affected jobs.

On the unloaded H723 bench, confirm LED recovery for the third fault and
third hang, NRST retry, K1 and BOOT0 DFU, cold boot, UID enumeration,
100 idle pings, malformed-request rejection, no stale traffic on reconnect
and startup without a host. Measure stack high-water marks and require more
than 1 KiB free per task. Reflash the normal build and record restored state.
Run the affected S3 bare-board smoke, keeping its prior configuration.


## Handoff

The first-party diff came in around 1,500 changed lines. TinyUSB is
pinned in the vendor manifest. The STM32 timebase uses TIM6 for
microseconds and enables DWT separately for fine measurements. The
USB transport forces re-enumeration after suspend/resume to clear any
in-flight endpoint packet. M7c needs a hardware check of that behavior
and an immediate D-36 DISARM path before enabling ARM.

The board-facing gate is deferred because the H723 and S3 ports were
absent. See the [hardware checklist](../hardware-checklist.md#m7a-h723-usb-cdc-and-recovery).
The H723 still needs measured on-board stack high-water marks and the
100-ping baseline.
