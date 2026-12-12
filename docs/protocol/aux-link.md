# Aux link protocol v3

The aux link connects DriveLink to an auxiliary controller ("aux") on the same
board. It is **board-internal**: the host never sees it, and it has its own
version byte, independent of core v13, time v1 and diag v4. Peers with
different versions refuse each other. The design is in
[the aux controller design](../../plans/aux_controller/design.md#5-aux-link-protocol);
the implementation is the pure C++20 library in
[`protocol/include/drivelink/protocol/aux_link/`](../../protocol/include/drivelink/protocol/aux_link/),
built into `drivelink::protocol` for DriveLink, the aux targets and vdev.

All multi-byte fields are little-endian. Floats are IEEE-754 binary32.
"Malformed" below means the decoder
rejects the frame or message; it is never applied.

## Exchanges

DriveLink is always the bus master. Each tick it runs, per aux:

- one **cyclic exchange**: a command frame down, a state frame up;
- a **mailbox exchange** with it, only in a tick the previous command
  announced (FLAGS bit 0, one tick ahead), at most one per tick.

The aux prepares each reply **before** its exchange starts, so a reply never
depends on the request it travels with: it carries state up to the previous
request and that request's sequence. The aux keeps two replies ready:

- the next **cyclic** reply, rebuilt after each cyclic request;
- the next **mailbox** reply, rebuilt after each mailbox exchange. The one
  for the exchange in tick n+1 is built after tick n's mailbox exchange, so
  its ack is never more than one exchange behind.

Command n with FLAGS bit 0 set means "a mailbox exchange runs with cyclic
exchange n+1". DriveLink sets it while either side has a mailbox fragment or
an ack to deliver, and runs every exchange it announced. The aux thus has a
whole tick to have the mailbox reply ready.

A transport moves one bus transfer at a time and never reorders frames; it
adds only its own wrapping (SPI padding and the like) and reports when each
exchange started. On **SPI and I2C** an announced mailbox exchange shares
the cyclic exchange's bus transfer, its frames after the cyclic ones:

| Bus | Request (down) | Reply (up) |
|---|---|---|
| SPI | command frame, zero padding up to offset L, mailbox request frame | state frame, zero padding up to offset L, mailbox reply frame |
| I2C | write: command frame, mailbox request frame | read: state frame, mailbox reply frame |

On SPI, L is the longer of the session's command and state frames, rounded
up to a multiple of 4 bytes, so both mailbox frames start at the same
offset and the transaction is L + 32 bytes. A transaction without a mailbox
exchange is L bytes. Each side ignores the padding.

## Frame

```
VERSION u8 | KIND u8 | NODE_ID u8 | SEQ u8 | payload | CRC16 u16
```

| Field | Meaning |
|---|---|
| `VERSION` | 3 |
| `KIND` | `0x01` cyclic request, `0x81` cyclic reply, `0x02` mailbox request, `0x82` mailbox reply. Bit 7 marks a reply, so a frame looped back by a miswired bus is refused. |
| `NODE_ID` | the aux's node id (I2C address or SPI CS slot), in both directions |
| `SEQ` | a request: DriveLink's counter for that kind, +1 per exchange. A reply: the `SEQ` of the last good request of its kind. |
| `CRC16` | CRC-16/CCITT-FALSE ([crc.hpp](../../protocol/include/drivelink/protocol/crc.hpp)) over every byte before it |

There is **no length field**. The length of each frame is fixed for its kind
and direction: cyclic frames by the session's channel layout, mailbox frames
by the link version. A receiver checks a frame at the length its own layout
gives and ignores any bytes after it (transport padding, or the rest of a
longer read). Checks run in this order: length, version, kind, CRC, node id,
then the payload's own rules. A frame for another node id is refused.

## Cyclic image

### Layout

The channel list agreed at CONFIGURE fixes both images: one field set per
channel, in channel order. At most **16 channels** per aux. The command
and state ceilings are 157 and 241 bytes, including the frame header and
CRC. A board may advertise smaller ceilings in HELLO. For instance, an
S3 on I2C advertises at most 160 state bytes to reserve 32 bytes in its
192-byte buffer for the mailbox. SPI needs up to 276 bytes in a packed
transfer (244 padded cyclic bytes plus 32 mailbox bytes).

| Class | Value | Command fields | State fields |
|---|---|---|---|
| Motor (PWM/DIR) | 1 | `duty i16` | none |
| Encoder (quadrature) | 2 | none | `count i32, sample_offset_us u32` |
| Servo | 3 | `output_us u16, fallback_us u16` | none |
| Closed-loop motor | 4 | `mode u8, setpoint f32, command_counter u32` | 17-byte basic or 57-byte full telemetry, as selected in CONFIGURE |

Until START, and whenever a side has no configuration, the layout is
**empty**: no channels, frames of 13 bytes each way. The empty image, and only
it, carries epoch 0.

### Command (DriveLink → aux)

```
ARM_GEN u16 | FLAGS u8 | FORCE_MASK u16 | EPOCH u16 | channel fields
```

| Field | Meaning |
|---|---|
| `ARM_GEN` | DriveLink's arm generation |
| `FLAGS` | bit 0: a mailbox exchange runs with the **next** cyclic exchange. Bit 1: DriveLink has a new session (see "Session"). Other bits reserved, 0. |
| `FORCE_MASK` | bit *i*: raw or closed-loop motor channel *i* is forced (PWM low). Bits on other channel classes or past the last channel are malformed. |
| `EPOCH` | the configuration this command was built for |
| `duty` | ±32767 is ±1.0 duty; -32768 is malformed |
| `output_us` | the servo pulse to output now, 0 = no pulses |
| `fallback_us` | the pulse to output after a watchdog trip, 0 = no pulses |
| `mode` | Closed-loop command mode: 0 open loop, 1 velocity, 2 position. Other values are malformed. |
| `setpoint` | Finite, in duty, rad/s or rad respectively. |
| `command_counter` | Advances on a new receipt after the current arm or mode boundary; wraps at 32 bits. A repeated value holds the command without making it fresh. |

The first frame with a changed arm generation or mode establishes the
counter baseline. DriveLink repeats the boundary until a valid cyclic reply
echoes its SEQ, then sends the latest post-boundary command. It sets the
force bit during an arm boundary.

### State (aux → DriveLink)

```
SESSION_ID u16 | EPOCH u16 | STATUS u8 | FAULT_MASK u16 | channel fields
```

| Field | Meaning |
|---|---|
| `SESSION_ID` | changes on every aux boot |
| `EPOCH` | the aux's active configuration, 0 = none |
| `STATUS` | bit 0: watchdog tripped, latched (see "Watchdog"); bit 1: unconfigured, set exactly when `EPOCH` is 0; bit 2: mailbox pending (the aux has a fragment to send). Other bits reserved, 0. |
| `FAULT_MASK` | bit *i*: channel *i* has a hardware fault. Bits past the last channel must be 0. |
| `count` | the encoder count |
| `sample_offset_us` | when the count was sampled, in µs after the start of the previous **cyclic** exchange: the one before the cyclic exchange carrying this reply. Mailbox exchanges between them don't count (on transports that send them separately). |

Closed-loop basic state, in order, is `position f32` (rad), `velocity f32`
(rad/s), `duty f32`, `velocity_target f32` (rad/s) and `flags u8`
(bit 0 is waiting for a fresh command, other bits are reserved and zero).
Full state appends velocity PID telemetry then position PID telemetry. Each
PID supplies five f32 values in order: error, P term, I term, D term and
integrator. All telemetry values must be finite.

### Watchdog

When no valid command arrives for the timeout CONFIGURE gave, the aux puts
every channel in its safe state and sets STATUS bit 0. A valid command is
one that decodes with the aux's layout and its epoch (or, while a START
switch is pending, the old layout and epoch or the new ones), or the empty
image; a command for another epoch is counted and its `SEQ` echoed, but it
neither feeds the watchdog nor drives anything. The trip is
**latched**: every motor channel stays forced, and bit 0 stays set, until a
command carries an arm generation newer than the one at the trip
(`armGenNewer`: up to 32767 steps ahead, with u16 wrap-around), or until the
aux drops its configuration (the empty-image transition below, or its own
reboot), since a rebooted DriveLink's generation starts over. Frames that
resume with the same generation release nothing, and a new START keeps the
latch. Servos return to `output_us` as soon as valid commands return.

The aux refuses CONFIGURE and START (REJECTED, reason 2) while any motor
channel is released (its force bit clear and the latch clear): DriveLink
sends them only while disarmed.

### Empty images

Each side decodes a cyclic frame with its own layout and, if that fails, as
the empty image at the start of the buffer. What it does with an empty image
is a **one-time transition** of its session, never a reaction to every empty
frame (both sides exchange empty images all through HELLO, CONFIGURE and
START):

- **The aux** drops its configuration, puts every output in its off state,
  clears the watchdog latch and replies with the empty image on an empty
  command that comes once a configured wire layout has run (either in running
  state after at least one good command with its current epoch since START, or
  during a reconfiguration START from a non-empty layout), and on any command
  with FLAGS bit 1 while it holds a started configuration (switched to or
  not). Both are DriveLink rebooting or restarting its session.
- **DriveLink** restarts the session only from its running state: on a new
  `SESSION_ID`, or on an empty or unconfigured reply after at least one good
  reply with the epoch it switched to at START.

## Mailbox

Mailbox frames are **32 bytes** both ways, a constant of the link version, so
HELLO can travel before any configuration. The 26-byte payload carries one
fragment:

```
FSEQ u8 | ACK u8 | MSG_ID u8 | INDEX u8 | LEN u8 | DATA[21]
```

| Field | Meaning |
|---|---|
| `FSEQ` | the fragment's sequence, 1..255 wrapping past 0 (never 0). 0: the frame carries no fragment, and `MSG_ID`, `INDEX`, `LEN` and `DATA` are 0. |
| `ACK` | the `FSEQ` of the last fragment this side accepted in order from its peer, 0 = none since a reset. It acks every fragment up to that one. |
| `MSG_ID` | the message id, nonzero |
| `INDEX` | bits 0–6: the fragment's index in its message; bit 7: last fragment |
| `LEN` | data bytes used, 0..21. Every fragment but the last has 21. |
| `DATA` | message bytes, zero after `LEN` |

A message body is at most **1024 bytes** (49 fragments). An empty body is one
last fragment with `LEN` 0.

### Window of two

The aux's mailbox replies are built one exchange ahead, so every ack arrives
one mailbox exchange late. Each direction keeps a **window of two** fragments
in flight, which moves one fragment per mailbox exchange without loss:

- A sender sends the next fragment while fewer than two are unacked. When an
  `ACK` names one of its unacked fragments, that one and every one before it
  are acked.
- When the oldest unacked fragment's ack is due (two of this side's mailbox
  exchanges after it went out) and has not come, the sender **goes back**:
  it sends that fragment again, then the next. Each go-back without progress
  waits one exchange longer, up to three more, so a periodic loss pattern
  can't hit every resend. Progress resets the wait.
- A receiver accepts only the fragment whose `FSEQ` follows the last it
  accepted, and acks it. The last two `FSEQ`s it accepted are duplicates
  (their ack was lost): it drops and acks them again. Any other `FSEQ` comes
  after a lost fragment: it ignores it and keeps its `ACK`, so the sender goes
  back.
- After a reset a receiver accepts any `FSEQ`, but only on a message's first
  fragment (index 0). Acking a later fragment would ack the lost ones before
  it.
- An index out of order in an accepted fragment (an index that does not
  follow, or another message's id) drops the partial message. A message that
  would exceed 1024 bytes is dropped.
- While a complete message waits to be taken, the receiver neither accepts nor
  acks new fragments, which holds the sender back.
- Each side calls for its next fragment exactly once per mailbox exchange:
  the aux when it builds the reply for the next one, even if the previous
  request was lost.

The duplicate, out-of-order and dropped counts are zero on a link without
loss.

### Streams and sessions

Both sides reset their mailbox streams when a session restarts: DriveLink on
a new `SESSION_ID` or a restart of its own, the aux on every command with
FLAGS bit 1. A reset keeps the side's `FSEQ` counter, so its next fragments
don't repeat what an unreset peer accepted last.

## Session

### Requests and responses

DriveLink sends every request; the aux answers each with exactly one response
whose id is the request's id with bit 7 set. The aux never sends a message on
its own. Request ids are `0x01`–`0x7E`. Bodies are decoded at their exact
length. DriveLink has one request outstanding at a time.

| Request | Id | Response | Id |
|---|---|---|---|
| HELLO | `0x01` | HELLO | `0x81` |
| CONFIGURE | `0x02` | CONFIGURE | `0x82` |
| START | `0x03` | START | `0x83` |
| COUNTERS | `0x04` | COUNTERS | `0x84` |
| SET_CLOSED_LOOP_PARAMS | `0x05` | SET_CLOSED_LOOP_PARAMS | `0x85` |
| RESET_INTEGRATORS | `0x06` | RESET_INTEGRATORS | `0x86` |
| a known id with a body it refuses | | REJECTED: `request_id u8, reason u8` | `0xFE` |
| any other id | | UNSUPPORTED: `request_id u8` | `0xFF` |

REJECTED reasons: 1 malformed (the body does not decode), 2 wrong state (for
example CONFIGURE while it runs its bootloader). DriveLink raises `LinkDown`
and records the reason.

**Timeout and retries.** DriveLink allows 16 mailbox exchanges without
progress (no fragment accepted or acked). Once the aux acknowledges the final
fragment of a live gain or integrator reset request, DriveLink adds one channel
control period rounded up to DriveLink loop ticks. The aux applies the request
at its next control tick. After a stall, DriveLink sends the request again, up
to 3 sends in all. After the third stall it raises `LinkDown` and restarts the
session. The cyclic watchdog runs independently.

### Sequence

1. **New session.** From boot, DriveLink sets FLAGS bit 1 in every command;
   the aux resets its mailbox streams on each one. DriveLink clears the bit
   once a cyclic reply's `SEQ` echoes a command that carried it, so the aux
   has reset, and only then starts the mailbox. A DriveLink that reboots
   again during bring-up just starts over.
2. **HELLO**, **CONFIGURE**, **START** over the mailbox, all with empty
   cyclic images.
3. **Running.** After START Ok both sides switch to the new layout and
   epoch (see START for when).

DriveLink restarts the session (back to step 1) on the transitions in "Empty
images", after a request's last retry, or on a REJECTED response.

### HELLO

The request body is empty. The response:

| Field | Meaning |
|---|---|
| `link_version u8` | the aux link version; anything but 3 is malformed |
| `fw_major u16, fw_minor u16, fw_patch u16` | the repo `VERSION` it was built from |
| `build_id u32` | its build identity |
| `mcu u8` | 1 ESP32-S3, 2 STM32F411 |
| `unique_id_len u8`, `unique_id[len]` | the MCU's unique id, at most 16 bytes |
| `transport u8` | 1 SPI, 2 I2C |
| `program u8` | 0 app, 1 bootloader |
| `max_channels u8` | the most channels it serves, at most 16 |
| `max_command_bytes u16, max_state_bytes u16` | the longest cyclic frames it handles (13..157, 13..241); CONFIGURE refuses a layout past them |
| `board_id u16, hwcaps_hash u32` | the generated hwcaps board ID and board table CRC-32 |

The body is 26 plus the unique ID length (at most 42 bytes). DriveLink
looks up the reported board and compares its table hash before validating
the node's pins and units. An unknown board or a table mismatch reports
`BoardMismatch` and permits only the empty cyclic image. DriveLink keeps
requested channels unavailable and sends neither CONFIGURE nor START.

### CONFIGURE

| Field | Meaning |
|---|---|
| `timeout_ms u16` | the effective watchdog timeout, 1..1000; any other value makes the aux refuse the whole request (REJECTED, reason 1) |
| `epoch u16` | the epoch START will switch to, never 0, and never the epoch running or already started: the aux refuses that request (REJECTED, reason 2), since only the epoch tells an old layout's frames from a new one's |
| `count u8` | 1..16 channel records |

Each record is `class u8` and its body:

| Class | Body |
|---|---|
| Motor (1) | `pwm_pin u8, dir_pin u8, pwm_freq_hz u32, unit u8` |
| Encoder (2) | `pin_a u8, pin_b u8, flags u8 (bit 0 pull-ups; others 0), glitch_ns u16, unit u8` |
| Servo (3) | `pwm_pin u8, pwm_freq_hz u16, unit u8, ledc_timer u8` |
| Closed-loop motor (4) | Motor body, then Encoder body, then `control_hz u16, telemetry u8`. Rate must be nonzero. Telemetry 0 selects basic, 1 selects full. |

The STM32 pin code is `port << 4 | pin` (PA0 is 0x00 and PB12 is 0x1C).
An ESP32 pin code is its GPIO number. The requested unit is required for
each peripheral. An encoder's two pins share one unit. An S3 servo names
the LEDC channel and its timer. A board without LEDC uses 0xFF for the
timer field. The largest CONFIGURE body is 277 bytes.

DriveLink checks a whole node's proposed allocation before sending
CONFIGURE. The aux checks every record before it changes anything and answers
`epoch u16, count u8`, then one result per channel:

| Result | Value |
|---|---|
| Ok | 0 |
| UnknownClass | 1 |
| NoSuchPin | 2 |
| PinFunction (the pin cannot serve this function) | 3 |
| PinConflict (used twice, or by the transport) | 4 |
| PeripheralBusy | 5 |
| FrequencyConflict (its timer's other channels differ) | 6 |
| UnsafePin | 7 |
| OutOfRange (including a missing or invalid unit) | 8 |
| TooManyChannels (past `max_channels`, or a cyclic frame longer than HELLO's `max_command_bytes` or `max_state_bytes`) | 9 |

It holds the new configuration for START only if every channel is Ok; any
other answer to a CONFIGURE (a refused channel or REJECTED) drops a
configuration it held from an earlier one.

### START

The request is `epoch u16` (never 0). The response is `epoch u16, result u8`:
0 Ok, 1 not configured, 2 epoch mismatch. On Ok the aux opens the new channels
and starts the watchdog with every output off: a motor needs a clear force bit
(and, after a watchdog trip, a newer arm generation), a servo a nonzero
`output_us`.

**Deferred wire-layout switch:** `StartResponse` itself rides in a mailbox
exchange while DriveLink still clocks the previous layout (`L_old`). The aux
therefore keeps replying with `L_old` until it receives a valid cyclic
command carrying the new layout and epoch (`L_new`), accepting both `L_new`
and `L_old` on receive (and decoding any packed mailbox frame in that
transfer at the matched layout's offset). On SPI the slave sizes its RX DMA
buffer for `max(L_old, L_new) + 32` bytes so `L_new` is never truncated.

- **DriveLink's side.** On START Ok it sends one more command at `L_old`
  without FLAGS bit 0 (running the mailbox exchange it already announced, if
  any), then switches: the next transfer is the first at `L_new`, and it is
  cyclic-only. Its reply was prepared at `L_old` before the switch, so
  DriveLink ignores it: no lost cycle, no session restart. Any mailbox ack
  it owes goes out after the switch.
- **While the switch is pending** the old channels are closed: replies in a
  non-empty `L_old` carry the right `EPOCH` and `STATUS`, but zero channel
  fields and `FAULT_MASK`, which DriveLink ignores from sending START until
  its switch transfer (it is disarmed then).
- **A retried START** for the epoch already started, pending or switched to,
  with no newer CONFIGURE held, answers Ok and changes nothing (its first
  answer was lost or late). A START after a newer accepted CONFIGURE applies
  that one.

### SET_CLOSED_LOOP_PARAMS and RESET_INTEGRATORS

Both requests start with `epoch u16, channel u8, token u32`. Epoch is
nonzero and identifies the accepted configuration, channel is a zero-based
index in it (0..15), and token is an opaque operation identifier. The aux
checks that the addressed channel is closed loop. A successful response
echoes those seven bytes under the corresponding response id. The aux
treats a retry of the same operation and address as the same transaction.

SET_CLOSED_LOOP_PARAMS carries one full snapshot after the address. The
body is exactly 64 bytes including the address.

| Fields after address, in order | Format and limits |
|---|---|
| Velocity gains, then position gains | Four f32 each: `kp, ki, kd` in 0..1000, `d_cutoff` in 0..5000 Hz |
| `duty_limit, velocity_limit, motor_duty_cap` | f32: duty limits 0..1, velocity limit 0.001..1000 rad/s |
| `counts_per_rev, gear_ratio, velocity_cutoff` | f32: 1..1000000 counts per motor revolution, 0.001..10000 motor revolutions per output revolution, 0..5000 Hz |
| Flags | u8: bit 0 inverts motor direction, bit 1 inverts the encoder count, remaining bits reserved and zero |

The initial snapshot is sent after CONFIGURE and before START. Its
acknowledgement confirms the aux has staged it for that epoch; the channel
starts with it installed. START returns REJECTED with WrongState if a
closed-loop channel in that epoch is still missing its snapshot. While
running, the aux acknowledges a new snapshot after applying it at the control tick. After a reset or a new
configuration, DriveLink sends the snapshot again before START.

RESET_INTEGRATORS uses only the seven-byte address. In a running
configuration the aux clears the two PID histories at a control tick and
acknowledges the operation.

Unknown epochs and addresses outside their closed-loop channels are
REJECTED with WrongState. A malformed body is REJECTED with Malformed.

### COUNTERS

The request body is empty. The response is eight `u32` counters since the
aux's boot: cyclic good, cyclic CRC errors, cyclic header errors (length,
version, kind, node id, malformed), cyclic epoch mismatches, mailbox good,
mailbox errors, mailbox duplicates, watchdog trips.

## DriveLink's side

DriveLink's `link.aux` node
([mod_aux_link](../../firmware/components/mod_aux_link/README.md)) is the
master. Where the rules above leave a choice, it does this:

- **Each tick** it polls the reply of the exchange it started the tick
  before, then starts the next one at the end of the tick, with that tick's
  commands. A reply that did not finish, fails a check or does not echo the
  previous request's `SEQ` is a lost cycle. An exchange the bus still has
  pending is polled again each tick and no new one starts until it ends;
  its late reply is discarded.
- **Mailbox frames** in replies before one echoes a new-session command are
  ignored: the aux prepared them before it reset its mailbox streams.
- **Restarts.** Besides the transitions in "Empty images", a new
  `SESSION_ID` restarts the session in any phase after the new-session
  handshake, except during a hold, which runs out first. A REJECTED or
  UNSUPPORTED answer, a refused channel or START, a HELLO, CONFIGURE or
  START response that does not decode or carries another epoch or channel
  count, and a HELLO that reports another link version or firmware
  `VERSION` hold the link down for 1 s on the empty image, then start a new
  session. While running, no good reply for the effective watchdog timeout
  restarts the session too.
- **Armed.** CONFIGURE, START and the switch run only while disarmed: a
  HELLO answered while armed waits for the disarm, and a CONFIGURE or START
  answered (or a switch due) while armed holds the link down as above.
  Armed while the link is not cyclic is a lost link (design §6.3).
- **Retries.** After a stall it sends the request again as a new message
  once its previous send was acked in full; a send still in flight keeps
  going back on its own, and the stall still counts as an attempt.
- **No channels.** A node no aux instance uses skips CONFIGURE and START: it
  runs on the empty image after HELLO (epoch 0, no watchdog on the aux).
- **Timeout.** The CONFIGURE timeout is the node's `timeout_ms`, or the floor
  of 3 loop periods + 5 ms + one cyclic and one mailbox exchange; a new value
  goes out by a new CONFIGURE, only while disarmed.

## Golden frames

Checked by the [protocol tests](../../protocol/test/).

| Frame | Bytes |
|---|---|
| Empty cyclic request, node 0, seq 0 | `03 01 00 00 00 00 00 00 00 00 00 B0 C3` |
| Empty cyclic reply of a reset aux, session 0x0042 | `03 81 00 00 42 00 00 00 02 00 00 EB F4` |
| Cyclic request, node 0, seq 5, arm gen 2, a mailbox exchange with the next cyclic one, epoch 1; motor at duty -0.5, servo output and fallback 1500 µs | `03 01 00 05 02 00 01 00 00 01 00 00 C0 DC 05 DC 05 E0 F2` |
| Idle mailbox request, node 0, seq 1, acking `FSEQ` 7 | `03 02 00 01 00 07`, 24 bytes of `00`, `C2 1D` |
