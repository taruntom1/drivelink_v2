# Aux test support (`drivelink_aux_test_support`)

Test-only C++20 static library shared by [`../native/`](../native/) (Phase 4)
and `firmware/test/native/` (Phase 5), keeping [`../../common/`](../../common/)
strictly embedded-only (no heap allocation or fault-injection harnesses).

| Header | Purpose |
|---|---|
| `aux_test/fake_bus.hpp` | `FakeBus`: models SPI full-duplex (zero-fill past prepared TX, RX DMA capacity cap) and I2C write-then-read (NACK, partial read with byte-0 reset, multi-slave isolation, stuck bus), simulated `TimeUs` clock, and one-shot or persistent fault injection. |
| `aux_test/fake_hal.hpp` | `FakeHal`: `Hal` fake that logs every channel open/write/close and driver-enable call in order, injects open failures, and holds simulated encoder counts and strap levels. |
| `aux_test/test_boards.hpp` | `stmBoard()` (fixed-timer SPI board) and `espBoard()` (pooled I2C board with two address straps), plus channel-record helpers. |
