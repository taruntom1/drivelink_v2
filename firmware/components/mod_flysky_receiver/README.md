# FlySky i-BUS receiver

## ESP32-S3 setup

Add one `receiver.flysky` instance to a non-real-time loop. The factory
`sensor` loop at 100 Hz is the supported setup. Set `uart.rx_pin` to a free
GPIO allowed by the core's pin policy. `uart.port` defaults to UART1. Choose
a different available UART if the build assigns UART1 to the DriveLink or
console link. Save and reboot to apply the layout or either UART setting.
No receiver-specific Kconfig options are needed. [Module items](../../../docs/protocol/types/receiver.flysky.md)

Use the receiver's i-BUS channel output and a shared ground. Verify the
receiver pin and voltage against the ESP32-S3 input rating before wiring.
Supply the receiver according to its own requirements and use level shifting
if needed. The ESP32-S3 pin is RX only, with a pull-up for the idle line.
The backend uses 115200 baud, 8 data bits, no parity and one stop bit.

The core checks GPIO conflicts, including the DriveLink link pins. Startup
also checks for a configured console or an installed driver on the selected
UART and rejects a second receiver. `InitFailed` identifies the startup
stage. The UART and pin are released on partial setup failure or teardown.

## Receive budget and freshness

Each sensor-loop tick polls at most 256 bytes with zero wait and handles a
fixed number of UART events. At 100 Hz a full-rate 115200 baud 8N1 stream
delivers about 115 bytes per nominal tick. An overrun, excessive backlog or
UART error increments `RxLost`. The backend discards suspect bytes within
the same read budget until it drains the backlog. The decoder resets and
the previous sample and timestamp remain available.

All ten channel pairs come from the newest accepted frame in the chunk.
Device monotonic timestamps measure when the loop reads the frame. The
subscription group latches the pairs, `sample.present`, `sample.fresh` and
`sample.age_us` together. While waiting, `sample.present` and `sample.fresh`
are false and age is `UINT32_MAX`. Use `sample.present` to determine whether
channel values and age are available. An available age saturates at
`UINT32_MAX - 1` microseconds.

The live saved `timeout_ms` is 1–60,000 ms and defaults to 100 ms. Freshness
updates on ticks, so choose a timeout that accounts for both the loop and
incoming frame cadence. At expiry, `sample.fresh` becomes false and the
last values stay visible. The next accepted frame refreshes the sample.
Freshness measures the i-BUS stream. Receiver firmware can continue sending
valid frames even if it loses the transmitter's radio signal.

## Calibration

Use the paused `calibration_set` action with channel (1–10), minimum, center
and maximum. Center accepts 0–4095, and each endpoint must be 1–4095 counts
from it on its respective side. The action rejects an invalid edit and
commits the three saved fields together for a valid edit. Use Save to persist
it. Read `chN.center`, `chN.below_center` and `chN.above_center` with generic
GET. Subtract `below_center` from center for minimum and add `above_center`
for maximum. A valid change affects the next accepted frame.

## Decoder

The decoder reads 32-byte i-BUS channel frames from a byte stream. It checks
the length, command and checksum and extracts the first ten channel values in
receiver order. It accepts split frames and retains a possible next header
after a corrupt candidate. The parser uses a fixed buffer and allocates no
memory during ingestion.

The receiver publishes all ten raw and normalized pairs together. Its caller
serializes access, supplies a monotonic microsecond timestamp for each chunk,
and uses the same clock for age queries. The sample records that timestamp
when the chunk completes at least one valid frame and uses the last valid
frame completed in the chunk. Call `resetDecoder()` when continuity is lost,
for example after an overrun. Reset discards buffered bytes and preserves
the last sample and its timestamp.

Each channel defaults to 1000, 1500 and 2000 for minimum, center and maximum.
Calibration uses a zero-based channel index. An edit is accepted only when
the minimum, center and maximum are strictly increasing. It applies to the
next valid frame. Raw channel values are preserved, and normalized values
are scaled on each side of center and clamped to -1 through +1.

Before the first valid frame, the receiver is waiting and sample and age are
unavailable. It marks a retained sample stale when its age reaches the
timeout, which defaults to 100 ms. A timeout edit re-evaluates freshness
against the same frame timestamp. It leaves the published values intact.

The [native tests](../../test/native) exercise decoding and the module with a
fake byte source. The [implementation plan](../../../plans/flysky_receiver/implementation-plan.md)
tracks physical receiver verification.
