# Firmware link

`drivelink::link::Link` owns framing, RX and TX workers, callback registration,
the command buffer pool and stream slots. A [byte transport](include/drivelink/link.hpp)
supplies RX wake and error events, reads available bytes, writes one frame, and
drains queued output. The [ESP-IDF UART adapter](../../platforms/esp_idf/uart_comm/README.md)
supplies the link with target settings. The [wire format](../../../docs/protocol/framing.md)
comes from the protocol library.

| Operation | Contract |
|---|---|
| `registerCallback` | Routes one message type on the RX worker. Reset the registration before destroying its captured state. Reset from a different task waits for any active callback. A callback may unregister itself. Callbacks must hand work off without blocking or allocating. |
| `receive` | Takes the next frame without a callback from a bounded FIFO. When the FIFO is full, RX drops the new frame. Supply a `FrameBuffer` that fits the configured payload capacity. A callback that hands off the whole frame can copy `FrameBuffer::storage_bytes` from `RxFrame::storage` when the capacities match. |
| `sendCommand` | Takes one preallocated buffer without waiting. Commands, responses and events have priority over streams. A full pool returns `NoMemory`. A stamped time reply owns its timestamp metadata until the TX worker patches its timestamp and CRC at transport handoff. |
| `openStream` and `sendData` | Open each slot during setup. It has two buffers, so a writer can replace pending data while TX sends another value. `sendData` makes one nonblocking attempt. A busy slot returns `Timeout` and increments `stream_skipped`. |
| `waitTxIdle` | Waits for every command buffer to return, including any buffer the TX worker currently owns. Uses the remaining timeout to drain the transport. An OTA reboot requires success. |

For a session-aware transport, `connection()` identifies the current
connection. RX discards its scanner window on a change, and queued frames and
TX slots carry the token captured when they were received or queued. A handler
that replies to a request passes the request token to `sendCommand`. The
transport checks the token at I/O handoff so a reconnect between enqueue and
write cannot send data to the new connection. Permanent transports such as
UART use token zero. `registerTimeResponder` installs the shared time protocol
handler and reports errors through an optional caller-supplied function.

RX retains buffered bytes after frame rejection and rescans after a partial
frame goes stale. The link joins both workers before releasing the transport.
The native suite uses a fake transport to exercise those contracts.
