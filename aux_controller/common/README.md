# Aux firmware common

The target-independent part of the aux controller firmware
([design](../../plans/aux_controller/design.md) §7): pure C++20, namespace
`drivelink::aux_common`, CMake target `drivelink_aux_common` (on
`drivelink_protocol`, `cascade` and `velocity_estimator`). Every aux target builds it. The native tests are in
[`../test/native/`](../test/native/) (the `aux-native` check) and the shared
test harness (`FakeBus`, `FakeHal`, test boards) is in
[`../test/support/`](../test/support/README.md).

## Rules

- No IDF, HAL, RTOS or OS headers, no clocks, logging, exceptions, RTTI or
  allocation. Time comes in as a `TimeUs`, a free-running u32 µs counter
  ([time.hpp](include/drivelink/aux_common/time.hpp)); spans compare across
  its wrap, and a `now` slightly older than the time it is compared with
  reads as "not yet" (a span of 2^31 µs or more is negative).
- Every call is bounded. The target must allow timer calls to read feedback
  and write outputs. Calls that can open or close channels through `Hal`
  (`ChannelBank::start`/`stop`, and
  `LinkSlave::init`, `onTransfer`, `onCyclic`, `onMailbox`, which apply
  START and drop configurations) run where the target's `Hal` open and close
  are allowed (a task on ESP-IDF). One context calls an object at a time;
  the target serializes (a spinlock, or one task).
- Link codecs and constants come from `drivelink::protocol::aux_link`
  ([docs/protocol/aux-link.md](../../docs/protocol/aux-link.md)).

## Board ([board.hpp](include/drivelink/aux_common/board.hpp))

A target's board file fills a `Board`:

| Field | Meaning |
|---|---|
| `transport` | SPI or I2C |
| `node_id_base`, `strap_pins` | the node id is the base plus the straps read high (strap *i* adds 1 << *i*), up to 3 straps; on I2C every combination must stay in 0x08–0x77 |
| `transport_pins`, `driver_enable_pin` | reserved: never in the pin table, refused by CONFIGURE |
| `pins` | the pin table HELLO reports (`link::PinEntry`) |
| `pools` | per peripheral kind, the units behind capabilities with unit `link::kAnyUnit` and how many distinct PWM frequencies they can run at once (0: each unit its own) |
| `max_channels`, `limits` | what CONFIGURE may ask for |

`checkBoard()` returns the first `BoardError`; a target refuses to start the
link on an error. Board-file rules it enforces:

- each peripheral kind serves only its functions: GPIO motor DIR (and DIR
  comes only from GPIO), a timer PWM or encoder, MCPWM and LEDC PWM, PCNT
  encoder;
- a fixed unit names its channel ("any channel" only with "any unit");
- a kind is either pooled (every capability "any unit", one pool) or fixed
  (no pool), so no hardware is handed out both ways;
- at most one pool per kind, never GPIO.

## CONFIGURE check ([configure_check.hpp](include/drivelink/aux_common/configure_check.hpp))

`configureNodeValid()` checks the node part (timeout 1–1000 ms; a request
that fails it is refused whole). `checkConfigure()` is a dry run: it answers
every record and, when all are Ok, fills a `Plan` with the resource behind
each pin. Per record, in order:

1. channel index below `max_channels` (`TooManyChannels`);
2. the board serves the class and has a pin for its main function (`UnknownClass`);
3. each pin: reserved (`PinConflict`), not in the table (`NoSuchPin`), used by
   an earlier accepted record or twice in this one (`PinConflict`);
4. an output (motor PWM and DIR, servo PWM) on a pin unsafe at reset
   (`UnsafePin`);
5. each pin serves its function (`PinFunction`);
6. the PWM frequency, glitch filter and control rate within `limits` (`OutOfRange`);
7. a peripheral: `PeripheralBusy` or `FrequencyConflict`.

Peripheral rules: a fixed unit's channels share one frequency; a channel of
a fixed unit is taken once; an encoder takes one unit for both pins (A and
B must name the same fixed unit, or the same pool) and a fixed unit whole.
An encoder whose A and B can never share a unit gets `PinFunction` (a
property of the board); `PeripheralBusy` means a fitting unit exists but is
taken.
`checkFrameLimits()` then holds an answer to the frame limits HELLO reports
(`max_command_bytes`, `max_state_bytes`): from the first channel whose
fields make either cyclic frame longer than its limit, every channel still
Ok becomes `TooManyChannels`.

Pool units are numbered from 0 in the order taken; `freq_slot` names the
pool frequency a PWM channel shares. Units are picked greedily in record
order and each pin's capabilities in table order, so a request a smarter
search could fit may be refused; a refused record takes nothing.
Closed-loop records resolve PWM, DIR, A and B in that order. The PWM and
encoder units are reserved together only when both resolve.

## HAL ([hal.hpp](include/drivelink/aux_common/hal.hpp))

The virtual interface a target implements: open, write and close per
channel class, encoder reads, the driver enable and the straps. Opens leave
the output off and may fail (the channel gets its fault bit); closes leave
the pins as at reset; `motorWrite` writes DIR only with a nonzero
magnitude; at boot the enable is off. Writes, reads, the enable and the
straps never block or allocate; opens and closes run only at START and when
a configuration is dropped, where the target allows them (a task on
ESP-IDF), and may allocate (the S3 target's opens create IDF driver
handles).

## Watchdog ([watchdog.hpp](include/drivelink/aux_common/watchdog.hpp))

No valid command for the configured timeout trips it, once per loss. The
trip **latches** (STATUS bit 0): it releases only when a command carries an
arm generation strictly newer than the one at the trip (`armGenNewer`), or
when the aux drops its configuration (`disable()`, for the empty-image
transition: DriveLink rebooted and its generation restarted; it also
forgets the last generation seen). A new START keeps it. Every valid
command feeds it: one for the configured layout and epoch (or, while a
START switch is pending, the old layout and epoch), or the empty image. A
command for another epoch does not (it drives nothing either).

## Channel bank ([channel_bank.hpp](include/drivelink/aux_common/channel_bank.hpp))

`start(plan)` opens the plan's channels (closing the old ones), `stop()`
drops the configuration, `feed()` and `apply()` take a valid command,
`poll()` runs the watchdog and finishes reversals. `readState()` fills
encoder counts and the latest closed-loop telemetry. Safety rules (ask
before changing one):

- **Off until commanded.** After START a motor needs a clear force bit (and
  after a trip a newer generation), a servo a nonzero output pulse.
- **Force bits.** A motor runs only while its force bit is clear, the latch
  clear and its hardware open; otherwise PWM low.
- **Trip.** Motors PWM low, then the driver enable off, then servos to their
  fallback pulse (0 stops them). Servos follow commands again as soon as
  frames return; motors only after the latch releases.
- **Reversal rule.** On a sign change: zero, at least one PWM period, then
  DIR and the duty of the latest command; a return to the old sign during
  the wait applies at once (no DIR change). After `start()` DIR counts as
  unknown, so the first nonzero output also waits one period from START. `poll()` completes a due
  reversal between commands, so call it at least once per PWM period of
  the slowest motor. It also marks each zero output settled once its period
  has passed, so a motor idle at zero for longer than the clock's 2^31 µs
  half range (~36 min) still drives at once, rather than waiting for the
  span to wrap.
- **Driver enable.** On only while configured, the latch clear and at
  least one motor released; switched on before a motor's PWM rises and off
  after every PWM is low.
- **Faults.** A channel that fails to open keeps its fault bit and stays off
  until the next START; it never toggles. A faulted encoder reads 0.
- `anyMotorReleased()`: the session refuses CONFIGURE and START while it
  holds.

### Closed-loop channels

START opens the motor and encoder at the same channel index. If the encoder
open fails, the bank closes the motor and latches the channel's fault bit
until the next START. `Hal::encoderSample()` can report a runtime read
failure. The bank stops the motor and sets its fault bit until a successful
sample. Output still needs a new command counter after recovery.

After force, disarm, a new arm generation, an encoder fault or a watchdog
trip, the cascade resets and holds PWM low until the channel can be released
and a fresh command arrives. While released, a mode change runs the shared
cascade's bumpless holding step. The first frame with a new arm generation
or mode records the counter baseline. The bank applies motor inversion and its
duty cap before sending the result through the shared reversal path. Duty
telemetry is the cascade output before the motor cap, inversion and reversal,
as for the local controller.

Call `serviceControl(now)` after checking the watchdog. It steps each due
channel once with the measured interval, counts missed deadlines, and gives
the target the next wake time through `nextControlDeadline(now)`.
Late wakes sample once and advance to the next period on the original
schedule. Raw encoder channels still sample as part of preparing a reply.

## Transfer framing ([transfer.hpp](include/drivelink/aux_common/transfer.hpp))

The byte geometry and packing for SPI and I2C transfers
([docs/protocol/aux-link.md](../../docs/protocol/aux-link.md)) are shared
with DriveLink in `protocol/`
([aux_link/transfer.hpp](../../protocol/include/drivelink/protocol/aux_link/transfer.hpp),
tested in `protocol/test/`); this header brings them into `aux_common`:

- **SPI:** cyclic frame zero-padded to `L = roundUp4(max(cmd, state))`; an
  announced mailbox frame follows at offset `L` (`L + 32` bytes total; max
  276 bytes in v2).
- **I2C:** cyclic frame concatenated directly with any announced mailbox frame
  (`cmd + 32` down, `state + 32` up).
- `PreparedReply`: the framed TX bytes (`tx`), whether a mailbox reply is
  packed (`packed`), and the minimum RX capacity (`rx_capacity`) the transport
  driver should accept so neither an unexpected packed transfer nor a growing
  layout switch at START is truncated by SPI DMA. LinkSlave keeps the storage
  behind `tx` zero up to `rx_capacity`, so an SPI driver may clock it for
  `rx_capacity` bytes; past `tx` an I2C driver sends filler (zero or 0xFF),
  never stretching SCL.

## Link slave ([link_slave.hpp](include/drivelink/aux_common/link_slave.hpp))

Passive pull-model state machine driven by a target transport driver and a
periodic timer:

- `init(now)`: runs `checkBoard()`, checks the identity's frame limits
  (`max_command_bytes` 13..157, `max_state_bytes` 13..241, else
  `BoardError::FrameLimits`), reads the address straps once via `Hal` to
  compute `nodeId()`, resets state (every counter, wire and local, restarts)
  and prepares the initial empty cyclic reply. Refuses to start
  (`ready() == false`) on an error.
- `onTransfer(rx, exchange_start, have_start, now)`: handles one completed SPI
  or I2C transfer (cyclic request plus packed mailbox request when announced
  one tick ahead), drives `ChannelBank` (`poll`, `feed`, `apply`) and
  `MailboxEndpoint`, samples encoders with `sample_offset_us` relative to the
  previous cyclic exchange's start, and rebuilds the next `PreparedReply`.
- `onCyclic(...)` / `onMailbox(...)`, `cyclicReply()` / `mailboxReply()`:
  separate-frame entry points for transports that do not pack mailbox frames
  into the cyclic transfer (future UART / CAN).
- `poll(now)`: checks the watchdog and due reversals, then serves due
  closed-loop control ticks. A watchdog change, a feedback fault change or a
  completed control request refreshes the prepared cyclic reply while keeping
  the packed mailbox fragment already prepared. It returns `true` so an idle
  transport driver can reload.
- **Closed-loop mailbox.** An accepted CONFIGURE holds the initial snapshots
  for its closed-loop channels, and START requires all of them. Live gains
  and resets acknowledge after the addressed channel's due tick. The latest
  completion per operation and channel covers retries without a second
  update or reset. A dropped session clears in-flight operations.
- **Session & deferred START switch:** serves `HELLO`, `CONFIGURE` (through
  `configureNodeValid()`, `checkConfigure()` and `checkFrameLimits()` against
  the identity's frame limits), `START`, `COUNTERS`, `REJECTED` and
  `UNSUPPORTED`. CONFIGURE is `REJECTED` as `Malformed` when its body or
  timeout is bad, and as `WrongState` while `anyMotorReleased()` or for an
  epoch that is running or started (frames carry no length: only the epoch
  tells the layouts apart). Any CONFIGURE that is not accepted drops a plan
  held from an earlier one. On `START` (`Ok`), channels open immediately
  (outputs off) while replies keep the previous wire layout (`L_old`) so
  `StartResponse` rides at `L_old` until DriveLink switches; `LinkSlave`
  accepts `L_new` (at the new epoch) or `L_old` on RX and switches its reply
  layout to `L_new` on the first valid `L_new` command. START applies a newly
  accepted CONFIGURE first; without one, a START for the epoch already
  started (pending or switched to) is idempotent `Ok`. While a switch is
  pending, `L_old` replies carry zero channel fields and fault bits (the old
  channels are closed; DriveLink ignores them until it switches).
- **Dropping the configuration:** an empty command once a configured wire
  layout has run, or any command with `kNewSession` while a configuration is
  started (switched to or not), drops it: channels closed, watchdog latch
  cleared. Both mean DriveLink rebooted or restarted its session.
- **Wrong epoch:** a command for another epoch counts in
  `cyclic_epoch_mismatches` and its `SEQ` is echoed, but it neither feeds the
  watchdog nor drives anything, so a DriveLink stuck on the wrong epoch trips
  the watchdog after `timeout_ms`.
- **Unexpected packed:** an unexpected packed transfer decodes only the cyclic
  command, ignores trailing bytes, increments `stats().unexpected_packed`, and
  leaves the mailbox state untouched.
