# FlySky receiver panel

Select a running `receiver.flysky` instance in **Layout**, then open
**Receiver**. The panel reads one Layout subscription containing all 23
signals, including the raw and normalized values of channels 1–10.

- **Waiting** means the receiver has yet to see a valid i-BUS frame. The
  channel readings and sample age are blank.
- **Fresh** shows the receiver's current readings and the reported frame age.
- **Stale** keeps the last valid readings visible as their age increases. A
  new valid frame restores freshness. Freshness measures the i-BUS stream.
- **Unavailable** indicates missing or incomplete GUI telemetry. The
  receiver panel requires a group large enough for all 23 signals.

Choose **Edit** on a channel to prefill its minimum, center, and maximum
from the device. **Apply** sends all three together. The applied values
remain in the table while you edit. After a successful readback, use the
global **Save** to keep the calibration through a reboot. The receiver uses
the new calibration starting with its next valid frame.

The panel is loaded by the discovered module type. It uses the configured
parameter snapshot, generic Layout action results, and the existing
subscription and Save lifecycle. [Receiver protocol](../../../../docs/protocol/types/receiver.flysky.md)
