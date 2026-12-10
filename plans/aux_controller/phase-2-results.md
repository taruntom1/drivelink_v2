# Phase 2 results: the SPI and I2C transport spike

Measured 2026-12-03 on two ESP32-S3 devkits with the spike app
[`firmware/test/aux_link_spike/`](https://github.com/taruntom1/drivelink_v2/tree/edd374eefc2ac45ae1171ba26bca6c54be4be4a7/firmware/test/aux_link_spike)
and its runner. The plan and the decisions taken from these results are in
[implementation.md, Phase 2](implementation.md#phase-2--transport-spike-spi-and-i2c);
the design changes are in [design.md](design.md) §5.4, §5.6, §5.7 and §13.

## Setup

- **Boards:** the bench board (`1cdbd446ff38`, COM3) is the DriveLink-side
  master, a second devkit (`1cdbd446eba8`, COM5) the aux-side slave. Both
  run the spike app (ESP-IDF 5.5.2, 240 MHz, FreeRTOS at 100 Hz), driven
  over their UART0 consoles at 115200 by `run_spike.py`, which reboots both
  boards before every test.
- **Wiring** (same GPIOs on both boards, jumper wires about 10 cm, internal
  pull-ups only): SPI on the FSPI IOMUX pins CS 10, MOSI 11, SCLK 12,
  MISO 13; I2C pair A 8/9 (slave I2C0, address 0x28) and pair B 4/5 (slave
  I2C1, 0x29). Without a breadboard the master's I2C0 outputs drive both
  pairs and its input is switched to the addressed pair before each transfer,
  so both slaves see every START and address but neither can disturb the
  other's transfer (Phase 9 covers a real shared bus). A marker line, slave
  GPIO 14 to master GPIO 14, and GND.
- **Frames:** the Phase 1 codecs. Layouts: `raw` (4 motors + 4 encoders,
  21 B down, 45 B up), `max` (16 encoders, 13 B down, 141 B up), `servo`
  (4 servos, 29 B down, 13 B up). Mailbox frames are 32 B.
- **Timing end to end:** the slave pulses the marker when it samples and
  reports the sample's offset from its exchange-start event; the master
  converts it with its own record of that exchange's start and compares
  with the marker edge it timestamped (`soff`, µs; negative = early).
- **Master loop:** `rtos_util::TaskTimer`, priority 10, core 1, as a
  real-time loop would run it. SPI uses zero-timeout queue and fetch; I2C
  blocking `i2c_master_transmit_receive`.

## SPI

10–20 k exchanges per run at 1 and 2 kHz (10 MHz unless noted), master
`spi_master` with `SPI_TRANS_DMA_BUFFER_ALIGN_MANUAL`, slave `spi_slave`
with its replies queued ahead.

| Measure | Result |
|---|---|
| Cyclic exchanges, 10–60 MHz, `raw` and `max` | 0 lost, 0 bad |
| 80 MHz | the slave receives, every reply fails (S3 slave TX limit 60 MHz) |
| Master queue / fetch cost | 5 / 2.5 µs typical, max 20 / 8 |
| Queue to CS falling edge | 26–27 µs, max 43 |
| Slave: CS rise to next reply loaded | 18 µs |
| Gap IDF leaves between two queued transactions | 20–21 µs (24–31 µs at 60 MHz) |
| Mailbox in a second transaction right behind (back to back) | clean at 10, 20 and 26.67 MHz; of 19998 mailbox replies at 40 MHz 1081 (`raw`) and 310 (`max`) bad or stale (the previous reply again), at 60 MHz 929 and 319: 1.6–5.4 % |
| Mailbox packed into the cyclic transaction (both mailbox frames at offset L = the longer cyclic frame rounded up to 4 bytes; the transaction is L + 32 bytes) | 0 bad at 10, 20, 40, 60 MHz, `raw` and `max`; also with a mailbox every third tick |
| `sample_offset_us` converted from the CS edge | −4…0 µs (to −13 µs at 60 MHz back to back) |
| ... converted from the queue time | −46…−26 µs (16 µs spread) |

**Conclusions:** the mailbox frames are **packed** into the announced tick's
cyclic transaction (user decision). `bus.spi` records the CS falling edge as
the exchange start (queue time plus 27 µs is within 16 µs). The clock is
limited by the PCB, not by the S3 (60 MHz on jumpers).

## I2C, IDF slave driver v2

1–2 k exchanges per run, `servo` layout unless noted. Two slave modes:
`pre` (the reply written after the previous exchange, the address-match
stretch cleared straight from `on_request`) and `req` (the reply written by a
task at `on_request`, the driver's own flow).

| Measure | Result |
|---|---|
| 100, 200, 400 kHz at 100 and 200 Hz, both modes | every exchange clean |
| Transfer time against the bit estimate | +100 µs (`pre`), +110–130 µs (`req`): 4.09 ms at 100 kHz, 2.09 ms at 200 kHz, 1.11–1.13 ms at 400 kHz |
| Address-match stretch | 1–2 µs (`pre`), 13 µs, max 35 (`req`) |
| Mailbox back to back (second transfer) at 400 kHz | clean; cyclic 1.12 ms + mailbox 1.65 ms |
| Mailbox packed into the cyclic transfer | clean; 2.62 ms |
| Two addresses (both controllers on the slave board) | clean, with and without packed mailbox |
| START detector (first SDA fall after ≥ 500 µs idle, a GPIO interrupt) | one per exchange; for the second address it marks the first address's START: its request arrived 1.87 ms after it |
| `on_receive` | at the repeated start, the request's bit time plus 21–31 µs after the START, ±2 µs |
| `sample_offset_us` from the START edge | −8…−4 µs (`pre`), −3…−2 µs (`req`) |
| ... from the master's transfer call | −113…−35 µs; call to START 33 µs, max 109 |
| SDA or SCL held low 100 ms by the slave | 3 master resets (9 pulses and STOP), back 90–99 ms after the fault began; see "the master's zero reads" below for the runs that never came back |
| Master dies mid-read (SCL forced low 50 ms) | 1 reset, back in 52–61 ms |
| Partial read (every 7th read takes 3 bytes) | **every later reply shifted for good** (see below) |

**The 10 ms timeout trap.** With the master's `xfer_timeout_ms` at 10 ms,
transfers failed with `ESP_ERR_INVALID_STATE` or stalled 2–4 ms, differently
on each boot: the driver converts with `pdMS_TO_TICKS`, which rounds down to
one 10 ms tick that expires anywhere from 0 to 10 ms. At 30 ms, 8 × 1000
exchanges were clean. `bus.i2c` must pass at least two ticks.

**The partial-read failure.** After a master reads only part of a reply (or
aborts mid-read), the S3 slave sends its own received address byte (`0x51`
for 0x28) first and then the FIFO, and stays one byte behind for good:

| Recovery tried | Partial reads (142 per run) |
|---|---|
| none | 852 of 858 later replies bad |
| TX FIFO reset before each reply (`flush=1`) | 852 bad |
| TX FIFO and FSM reset (`flush=2`) | 852 bad |
| re-create the v2 device when bytes were left (`flush=3`) | 0 bad |
| re-create the v2 device before every reply (`flush=4`) | 0 bad; 236 µs, max 493, with allocations |

On the S3 `i2c_slave_write`'s dirty-FIFO reset is compiled out (it is built
only for targets that can't read the stretch cause), and nothing short of a
peripheral reset clears the state.

**The master's zero reads.** In 4 of about 60 runs with SDA held low by the
slave (driver v2 `pre`, `req` and `flush=3`, and the register-level slave),
every reply after the fault was bad until the run ended (198 of 297): the
master read `19 19 …` once and then only zeros, while the slave received
and answered every request. This was first taken for the slave's shift; the
bytes show it is the master. On the S3 `i2c_master_bus_reset` resets only
the FSM (`SOC_I2C_SUPPORT_HW_FSM_RST`) and clocks the bus free by GPIO, not
the peripheral. A master that also deleted and re-created its bus after
each reset (`reinit=1`) was tried, but the fault did not come back in 24
more runs with or without it, so the cure is unproven.

## I2C, register-level slave

`i2c_slave drv=ll`: its own ISR on the controller (IRAM), the reply
preloaded into the TX FIFO, the request taken at the read-address match, and
after the STOP of a transfer that touched it a peripheral reset
(`i2c_ll_reset_register`), reconfigure and preload. The S3 raises
transfer-complete for every STOP on the bus, so the slave resets only when
it was addressed since the last reload, a byte left its preloaded TX FIFO,
or its last reload ran into a busy bus; after other addresses' STOPs it does
nothing. The ISR and the task share their state under a spinlock (they run
on different cores), and the task builds each reply in its own buffer. These
are the numbers after the independent review's fixes; the first version
(reset after every STOP, no lock) measured the same within a few µs.

| Measure | Result |
|---|---|
| 100, 200, 400 kHz at 100 and 200 Hz | every exchange clean (1–2 k each) |
| Packed mailbox (every tick, every third tick) | clean |
| Two addresses, with and without packed mailbox | clean; each slave saw 1000 STOPs of the other address and did not reset for them |
| Partial reads (142 per run) | 0 bad; with only the FIFOs reset (`rst=0`), 852 bad, so the fault is the S3 controller, not the driver |
| Stuck bus (SDA, SCL held 100 ms; master dying mid-read), 6 runs each | back in 51–99 ms, at most one bad reply per fault, never shifted |
| Reply build, reset, reconfigure and preload | typical 15 µs (`servo`), 21 µs (packed), 24 µs (`raw`); max 56 |
| Address-match stretch, from ISR entry (interrupt latency not included) | 4–6 µs |
| Start estimate "request end minus bit time" vs START edge | +11…+25 µs late for 21–29 B requests, +71 µs for 61 B (the real SCL period is about 6 % longer than nominal at 400 kHz with internal pull-ups) |
| Start estimate "first request byte (RX watermark 1) minus two bytes" | −5…+1 µs at 100–400 kHz |
| `sample_offset_us` end to end: START edge / request end / first byte | −4…−2 / −26…−22 / −4…+2 µs |
| Stale first-byte time | once per bus fault, from the aborted transfer |

**Conclusions** (user decisions): Phase 6's S3 I2C slave is this
register-level slave, resetting its peripheral after every transfer that
touched it; its exchange-start event is the first request byte minus two
byte times, checked against the request's end, with "request end minus bit
time" as the fallback. The mailbox frames are packed into the cyclic
transfer, as on SPI. `bus.i2c` records the transfer call time plus 33 µs. A
START detector is not used: on a shared bus it marks another aux's exchange.

## Not measured here

- A real shared I2C bus (one slave disturbing another's transfer), and the
  shortest gap after one aux's STOP at which the next aux still answers
  (the spike's second address followed 1.1–2.7 ms after the first's START):
  Phase 9.
- A packed transfer the aux didn't expect (it missed the announcing
  command): the spike's slave always knew. Phases 4 and 5 add it to the
  conformance suite (design §13).
- The cure for the master's zero reads after a stuck SDA (above): Phase 5
  detects and recovers, Phase 7 checks it on the bench.
- External pull-ups and the PCB's SPI clock limit: the PCB phase.
- The slave's own SCL-low timeout (release after the master stops mid-byte):
  the master's 9-pulse clear always freed the bus first; Phase 6 adds the
  S3 slave's timeout and Phase 7 checks it.
