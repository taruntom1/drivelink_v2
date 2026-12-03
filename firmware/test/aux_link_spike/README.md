# Aux link transport spike

The Phase 2 spike of the [aux controller](../../../plans/aux_controller/implementation.md#phase-2--transport-spike-spi-and-i2c):
one ESP-IDF app that runs SPI and I2C exchanges of aux link frames between
two ESP32-S3 devkits, as master (DriveLink side) or slave (aux side), and
measures them. Results: [phase-2-results.md](../../../plans/aux_controller/phase-2-results.md).

It is a reference, built by hand and outside every check; Phase 6 deletes it
once the S3 aux target covers its drivers. `i2c_ll_slave.cpp` is the seed of
Phase 6's I2C slave.

## Build and flash

After the ESP-IDF export in [docs/development.md](../../../docs/development.md):

```powershell
idf.py -C firmware/test/aux_link_spike build
idf.py -C firmware/test/aux_link_spike -p COM5 -b 921600 flash
```

It uses the firmware's partition table, so NVS survives. Flashing a board
that runs DriveLink firmware replaces it: back up 0x0–0x9000, `otadata` and
`ota_0` first (`esptool read_flash`) and write them back afterwards.

## Wiring

The same GPIOs on both boards, plus GND:

| Signal | GPIO |
|---|---|
| SPI CS, MOSI, SCLK, MISO (FSPI IOMUX) | 10, 11, 12, 13 |
| I2C pair A (slave I2C0, address 0x28): SDA, SCL | 8, 9 |
| I2C pair B (slave I2C1, address 0x29): SDA, SCL | 4, 5 |
| Marker (slave output → master input) | 14 |

The master's I2C0 outputs drive both pairs and its input is switched to the
addressed pair before each transfer, so two slave addresses run without a
breadboard. Internal pull-ups only.

## Console

UART0 (the CH343 port) at 115200; one command per line, every answer one
JSON line. Arguments are `key=value`.

| Command | Does |
|---|---|
| `ping` | `{"ready":1,...}` with the app, version, MAC and running slaves |
| `pin pin=N mode=out\|up\|down\|off [level=0\|1]` | drive or read a wiring pin (only the pins above), for the jumper check |
| `spi_master hz= n= clk= layout= mbx= pack= cs_post= node=` | run `n` exchanges at `hz` and print the result |
| `spi_slave layout= pack= node= prio=` | start the SPI slave; `stop` prints its result |
| `i2c_master hz= n= clk= layout= mbx= pack= both= short= short_reset= reinit= tmo= abort_at= abort_us= abort_ms= idle= core=` | run `n` I2C exchanges |
| `i2c_slave [drv=v2] mode=pre\|req layout= pack= flush=0..4 both= idle= prio=` | start the driver-v2 slave |
| `i2c_slave drv=ll layout= pack= both= rst=0\|1 start=edge\|recv\|byte clk= recv_c= byte_c=` | start the register-level slave |
| `i2c_hold line=sda\|scl ms= inst=` | the running I2C slave holds its own line low (a stuck slave) |
| `stop` | stop the running slave and print its result |
| `reboot` | restart the app (a clean state for the next test) |

Main arguments:

- `layout`: `raw` (4 motors + 4 encoders), `max` (16 encoders), `servo`
  (4 servos), `empty`.
- `mbx=K`: announce a mailbox exchange every K ticks (one tick ahead);
  `pack=1` packs its frames into the cyclic transfer, otherwise a second
  transfer follows (driver-v2 I2C and SPI only).
- `both=1`: two I2C slave addresses (pair A and pair B).
- `short=K`: every Kth I2C read takes only 3 bytes (a partial read).
- `flush` (driver v2): 0 nothing, 1 TX FIFO reset before each reply, 2 also
  an FSM reset, 3 re-create the device when bytes were left, 4 re-create it
  before every reply.
- `rst` (register level): 1 peripheral reset before every reply, 0 FIFO
  resets only. The register-level slave reloads after a STOP only if the
  transfer touched it (addressed, a TX byte gone, or its last reload met a
  busy bus).
- `reinit=1` (master): after each bus reset also delete and re-create the
  bus (a full peripheral reset).
- `recv_c`, `byte_c` (register level): µs subtracted from the two start
  estimates, signed.
- `start` (register level): the exchange start its replies use: `edge` (a
  START detector on SDA), `recv` (the request's end minus its bit time at
  `clk`), `byte` (the first request byte minus two bytes).
- `abort_at=T`: at tick T the master forces SCL low `abort_us` into the
  transfer for `abort_ms`.

## Runner

`run_spike.py` (pyserial) drives both boards: before each test it reboots
both, starts the slave, runs the master, stops the slave and prints a
summary; `--out` appends both JSON results to a JSONL file.

```powershell
python firmware/test/aux_link_spike/run_spike.py --master COM3 --slave COM5 --wire-check
python firmware/test/aux_link_spike/run_spike.py --master COM3 --slave COM5 --suite ll-stuck --out build/spike_results/ll-stuck.jsonl
python firmware/test/aux_link_spike/run_spike.py --list
```

`--wire-check` drives every jumper both ways. Suites: `spi-smoke`,
`spi-basic`, `spi-clock`, `spi-pack`; `i2c-smoke`, `i2c-basic`, `i2c-mbx`,
`i2c-two`, `i2c-short`, `i2c-timing`, `i2c-stuck` (driver v2); `ll-basic`,
`ll-mbx`, `ll-two`, `ll-short`, `ll-timing`, `ll-stuck`, `ll-reinit`
(register level; `ll-reinit` holds SDA with the master's `reinit` off and
on).
A third element in a suite's test is sent to the slave one second into the
master's run (the stuck-line holds).
