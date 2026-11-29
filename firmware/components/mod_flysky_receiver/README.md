# FlySky receiver logic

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

Phase 1 builds this logic in the [native tests](../../test/native). See the
[implementation plan](../../../plans/flysky_receiver/implementation-plan.md)
for the ESP32-S3 backend and physical receiver verification.
