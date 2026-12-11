# ESP32-S3 aux target

The aux controller firmware for an ESP32-S3 ([design](../../../plans/aux_controller/design.md)
§5.7, §7): an ESP-IDF 5.5.2 project on the [aux common code](../../common/README.md)
(`LinkSlave`, `ChannelBank`, the `Hal`), with an SPI and an I2C slave driver,
the `Hal` over the firmware's own drivers, and build-time board files. The
`aux-s3` check builds it with zero warnings for each board file; `aux-native`
tests its pure parts. Build and flash commands:
[development guide](../../../docs/development.md); the bench devkit:
[bench](../../../docs/bench.md).

## Layout

| Path | What |
|---|---|
| `include/aux_s3/` | Pure headers, built natively too: `S3Board` (a board file's type), the identity helpers (version string, session id), the exchange-start estimates, the HAL value conversions |
| `boards/` | Board files (pure): `devkit.hpp` with `devkitSpi()` and `devkitI2c()` |
| `main/` | The IDF side: `app_main.cpp`, `s3_hal`, `spi_slave`, `i2c_slave`, `link_runner`, `stats` |
| `sdkconfig.defaults`, `sdkconfig.board_i2c` | The configuration; the I2C fragment picks the I2C board |

The project adds `protocol/`, `aux_controller/common/` (an IDF component
under ESP-IDF), the shared `cascade`, `pid` and `velocity_estimator` libraries,
and the firmware's `motor_hal`, `rotary_encoder_hal`, `servo_hal` and
`rtos_util` components.

## Board files

A board file fills an `S3Board`: the common `Board` (transport, node id and
address straps, transport and driver-enable pins, the pin table HELLO
reports, the peripheral pools, the limits) plus the transport's own pin
numbers and, for I2C, the master clock the exchange-start estimate assumes.
The Kconfig choice `AUX_S3_BOARD` picks one at build time; the aux stores no
channel configuration. A new board file is a function in `boards/`, a Kconfig
choice entry, a case in `app_main.cpp`'s `board()`, an sdkconfig fragment
and an `aux-s3` build of it, and a test in `test_s3_target.cpp`.

The devkit boards (`boards/devkit.hpp`), wired like DriveLink's bench buses:

| | SPI board (default) | I2C board (`sdkconfig.board_i2c`) |
|---|---|---|
| Transport | SPI2 slave, CS 10, MOSI 11, SCLK 12, MISO 13 (its IOMUX pins), mode 0 | I2C0 slave, SDA 4, SCL 5, 400 kHz assumed |
| Node id | 0 (DriveLink's first CS slot) | 0x28, plus GPIO 15 (adds 1) and GPIO 16 (adds 2) read high at boot: 0x28..0x2B |
| Driver enable | GPIO 14, high enables (needs a board pull-down) | GPIO 14 |

Both offer the same 18 pins: 0, 1, 2, 3, 6, 7, 8, 9, 17, 18, 21, 39, 40, 41,
42, 45, 46, 47, each for MCPWM motor PWM, LEDC servo PWM, PCNT encoder A/B or
GPIO motor DIR (the S3 routes them through its pin matrix). That is the
module pins of DriveLink's S3 devkit ([its board table](../../../docs/boards/esp32s3_devkit.md)) less both
buses' pins (so one devkit can be wired to both buses and reflashed to
switch), the straps, the enable and the RGB LED pins 38 and 48. The
strapping pins 0, 3, 45 and 46 are flagged unsafe at reset: CONFIGURE refuses
outputs on them. Pools: 6 MCPWM operators (each motor its own timer and
frequency), 8 LEDC channels on 4 frequencies, 4 PCNT units. Each open takes
the unit the plan resolved for its pin (`Resource::unit`; a servo's LEDC timer
is its `freq_slot`), so the HAL pools never pick one (D-68). Limits: motor PWM
5..100 kHz, servo 50..333 Hz, glitch filter up to 12787 ns and closed-loop
control 125..1000 Hz per channel.

## Rules

- **One context.** The link task (`link_runner`, core 1, priority 20) makes
  every `LinkSlave` and `Hal` call. The slave interrupts only move bytes and
  timestamps and wake it; a 1 kHz `esp_timer` wakes it for
  `LinkSlave::poll()` (the watchdog and due reversals; a reversal's zero may
  last up to one poll period longer than its PWM period). Each driver keeps
  its interrupt-task state under one spinlock: the I2C interrupt runs on the
  link task's core, the GPIO interrupts (SPI's NSS edges) on core 0, where
  `app_main` installs their service.
- **Control timer.** A one-shot `esp_timer` wakes the same link task at the
  earliest closed-loop deadline. It runs independently of the bus, with its
  own measured interval per channel. The task samples due channels after
  handling completed transfers and checking the watchdog. If programming the
  one-shot fails, the periodic poll still serves overdue channels and the
  task tries programming the next deadline again.
- **Outputs off until commanded.** At boot every channel pin is as at reset
  and `S3Hal::init` drives the driver enable low; until then (the ROM, the
  bootloader, early `app_main`) the enable pin floats, so the board needs a
  pull-down on it, as on every aux output (design §6.2). A board check
  error, a failed transport start or a failed HAL init leaves the link
  stopped. Closing a channel puts its pins back to input with a weak
  pull-down.
- **A hung link task.** The link's own watchdog is polled by the link task,
  so it can't trip while that task hangs. The task is on the task watchdog
  with a 1 s timeout (`CONFIG_ESP_TASK_WDT_TIMEOUT_S`, the minimum) and
  `CONFIG_ESP_TASK_WDT_PANIC`: a hang resets the aux within about 1 s, the
  longest timeout CONFIGURE allows, and every output goes back to its reset
  state.
- **Logging.** After the boot lines `app_main` sets every log tag to WARN:
  the firmware HALs log each channel open and close at INFO, and on the
  UART console a line costs ~10 ms of the link task at START, past the
  watchdog's timeout. Only a refused open (a warning) still logs there.
- **Allocation.** Setup allocates (the slave, the DMA buffers). Channel opens
  and closes create and free the drivers' handles, at START and when a
  configuration is dropped only (the `Hal` rule). Nothing allocates, blocks
  or logs per exchange or in an interrupt; interrupt code is in IRAM.
- **Identity.** HELLO reports the app version (the root `VERSION`), the first
  four bytes of the ELF SHA-256 as the build id, the factory MAC as the
  unique id, and a session id from the hardware RNG that is never 0 and never
  the last boot's (kept in RTC memory across a reset). The frame limits are
  the link's ceilings on SPI (157-byte command, 241-byte state). I2C
  advertises 157/160 bytes to keep either direction, including any 32-byte
  mailbox, within its 192-byte buffers.

## SPI slave

ESP-IDF's `spi_slave` on SPI2 with DMA. One transaction is queued at a time:
the prepared reply, zero-filled to `PreparedReply::rx_capacity`, with the
same RX capacity, so neither a packed transfer the aux didn't expect nor the
longer layout after START is cut short. The exchange start is the NSS
falling edge: a GPIO interrupt logs edges in a ring and the transfer takes
the latest one at or before its end (an exchange clocked while no reply was
queued leaves an edge but no transfer). After a transfer the link task
hands the bytes to `LinkSlave::onTransfer` and queues the next reply.

Limits: the master must not clock the next exchange before the reply is
queued (the transfer's processing plus the slave's ~18 µs reload, design
§5.7); an exchange that finds none reads zeros and is a lost cycle. A reply
`poll()` rebuilds between exchanges (the watchdog latch) can't replace the
queued one, so the latch shows one exchange later (`stale_reply`).

## I2C slave

A register-level slave on the I2C controller, grown from the Phase 2 spike:
the IDF slave driver can't recover from a partial read on the S3 (design
§5.7). Its own IRAM interrupt takes the request from the RX FIFO and, at the
read-address match, tops up the preloaded reply and releases SCL; the link
task hands the request to `LinkSlave` and, at the STOP, resets the
controller and preloads the next reply.

- A STOP resets the controller only if the transfer touched it (addressed,
  a byte gone from the preloaded TX FIFO, or a reload that met a busy bus);
  other STOPs on a shared bus are counted and ignored.
- Past the reply the master reads zeros (up to 192 bytes), never a stretched
  SCL. `leftover` counts reloads whose reply the master didn't read whole
  (a partial read, or an exchange aborted before the read).
- The exchange start is the first request byte (the RX FIFO watermark at one
  byte) minus two byte times when the read-address match follows it by the
  request's byte times ±25 %; otherwise the match minus the whole request's
  bit time (`start_fallback`). Bit times use the board's clock, so it must
  match DriveLink's `bus.i2c` `clock_hz`.
- The reload waits for the bus to go idle without blocking the link task. A
  bus still busy after 20 ms, or a request without a STOP for 20 ms, resets
  the controller anyway, which lets go of SDA and SCL; the next STOP reloads
  again.

## Console

UART0 (the devkit's USB-UART bridge) at 115200. The boot log names the board,
the transport and its pins, the node id and strap levels, the session id and
the version. With `CONFIG_AUX_S3_STATS_LOG` a task prints every
`CONFIG_AUX_S3_STATS_PERIOD_MS` (5 s):

- `aux link:` the eight wire counters, the local slave stats, the active and
  wire epochs, a pending START switch, the watchdog latch, the link task's
  wakes and its longest service in the last second;
- `aux driver:` the driver's counters (SPI: `transfers`, `nss_falls`,
  `no_edge`, `queue_err`, `stale_reply`; I2C: `exchanges`, `empty_req`,
  `start_fallback`, `reloads`, `timeout_reloads`, `busy_timeouts`,
  `leftover`, `write_only`, `other_stops`, `touched_stops`, `tx_empty`,
  `rx_overflow`), the HAL's write errors and refused opens, and both tasks'
  free stack.
- `aux control:` completed and missed control ticks across the channels and
  maximum deadline lateness in µs for the current configuration.
  `timer_errors` counts wake timer errors since the task started.
  The independent poll wake retries failed timer start or stop operations.
