# Aux test support (`drivelink_aux_test_support`)

Test-only C++20 static library shared by [`../native/`](../native/) (Phase 4)
and `firmware/test/native/` (Phase 5), keeping [`../../common/`](../../common/)
strictly embedded-only (no heap allocation or fault-injection harnesses).

| Header | Purpose |
|---|---|
| `aux_test/fake_bus.hpp` | `FakeBus`: models SPI full-duplex (MISO clocks the reply storage up to `rx_capacity`, which LinkSlave keeps zero past the reply, then zeros) and I2C write-then-read (0xFF filler past the reply, NACK, partial read with byte-0 reset, write-only exchanges, multi-slave isolation, stuck bus), both capping slave RX at `rx_capacity`; a simulated `TimeUs` clock; one-shot or persistent fault injection. Not modelled: SCL stretching, DMA alignment, a slave late to reload its reply. |
| `aux_test/fake_hal.hpp` | `FakeHal`: `Hal` fake that logs every channel open/write/close and driver-enable call in order, injects open failures, and holds simulated encoder counts and strap levels. |
| `aux_test/test_boards.hpp` | `stmBoard()` (fixed-timer SPI board) and `espBoard()` (pooled I2C board with two address straps), plus channel-record helpers. |
