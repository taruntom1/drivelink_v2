# ESP-IDF master buses

This component implements the [shared bus interfaces](../../../components/bus_master/README.md)
for the main ESP32-S3 target. It contains ESP-IDF handles, GPIO and timeout
conversion, and returns the original ESP-IDF error values for v12.

I2C uses a repeated START for write-then-read. Each driver wait rounds up to
whole ticks and adds one tick. Line clearing uses bounded open-drain clocks
and leaves the lines released. The auxiliary bus module owns the recovery
schedule and retains its claim while the controller and peer handles reopen.

SPI opens the unit its caller names (2 or 3: SPI2 or SPI3), refusing more
chip selects than that unit has. It allocates
DMA storage during setup, queues and retires with zero wait during a tick, and
reports the matching falling chip-select edge when available. After the owner
stops, teardown briefly waits for active DMA. It retains storage the driver
still owns if teardown fails.
