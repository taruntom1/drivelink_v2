# Master bus interfaces

The target provides implementations of the interfaces in `include/bus_master/`.
The auxiliary bus modules reserve ports and budget loop time. The BNO055
adapter handles sensor register addressing and settling. Both I2C clients use
the same master implementation and share `mod_bus`'s port claim pool.

- `I2cMaster` opens a controller, attaches addressed devices and runs bounded
  write or write-then-read transfers. Callers remove devices before closing
  the controller, including during recovery. They keep ownership of the port
  through a close, line clear and reopen. A failure carries the platform's raw
  error for v12 diagnostics.
- `SpiMaster` owns the queued transaction, DMA storage and chip-select time
  capture. A caller adds each slot at setup and keeps at most one transaction
  pending per slot. Queue and poll have zero wait. The received span remains
  valid until that slot queues again or closes.
- `Boot0` holds the optional output low until reset or destruction. Pin
  checks and electrical operations are supplied by the platform.

See the [ESP-IDF implementation](../../platforms/esp_idf/bus_master_idf/README.md)
and the [auxiliary bus policies](../mod_bus/README.md).
