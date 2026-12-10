# UART transport rules

Follow the [firmware rules](../../../CLAUDE.md),
[link contract](../../../components/link/README.md) and
[framing spec](../../../../docs/protocol/framing.md).

- Keep UART events as wakeups and error reports. Preserve buffered input for
  the shared scanner after a driver error.
- Keep the UART driver alive until the shared link has joined its workers.
- Preserve the driver's bounded RX waits and the TX drain timeout.
- Build the [standalone UART HIL app](../../../test/uart_comm/) with the same
  transport as the main S3 image.
