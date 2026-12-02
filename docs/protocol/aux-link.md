# Aux link protocol v1

The aux link connects DriveLink to an auxiliary controller ("aux") on the same
board. It is **board-internal**: the host never sees it, and it has its own
version byte, independent of core v12, time v1 and diag v3. Peers with
different versions refuse each other. The design is in
[the aux controller design](../../plans/aux_controller/design.md#5-aux-link-protocol);
the implementation is the pure C++20 library in
[`protocol/include/drivelink/protocol/aux_link/`](../../protocol/include/drivelink/protocol/aux_link/),
built into `drivelink::protocol` for DriveLink, the aux targets and vdev.

All multi-byte fields are little-endian. "Malformed" below means the decoder
rejects the frame or message; it is never applied.

## Exchanges

DriveLink is always the bus master. Each tick it runs, per aux:

- one **cyclic exchange**: a command frame down, a state frame up;
- a **mailbox exchange** right after it, only while either side has a
  mailbox fragment or an ack to deliver, at most one per tick.

The aux prepares each reply **before** its exchange starts, so a reply never
depends on the request it travels with: it carries state up to the previous
request and that request's sequence. A transport moves one exchange at a time
and never reorders frames; it adds only its own wrapping (SPI padding and the
like) and reports when each exchange started.

## Frame

```
VERSION u8 | KIND u8 | NODE_ID u8 | SEQ u8 | payload | CRC16 u16
```

| Field | Meaning |
|---|---|
| `VERSION` | 1 |
| `KIND` | `0x01` cyclic request, `0x81` cyclic reply, `0x02` mailbox request, `0x82` mailbox reply. Bit 7 marks a reply, so a frame looped back by a miswired bus is refused. |
| `NODE_ID` | the aux's node id (I2C address or SPI CS slot), in both directions |
| `SEQ` | a request: DriveLink's counter for that kind, +1 per exchange. A reply: the `SEQ` of the last good request of its kind. |
| `CRC16` | CRC-16/CCITT-FALSE ([crc.hpp](../../protocol/include/drivelink/protocol/crc.hpp)) over every byte before it |

There is **no length field**. The length of each frame is fixed for its kind
and direction: cyclic frames by the session's channel layout, mailbox frames
by the link version. A receiver checks a frame at the length its own layout
gives and ignores any bytes after it (transport padding, or the rest of a
longer read). Checks run in this order: length, version, kind, CRC, then the
payload's own rules.

## Cyclic image

### Layout

The channel list agreed at CONFIGURE fixes both images: one field set per
channel, in channel order. At most **16 channels** per aux.

| Class | Value | Command fields | State fields |
|---|---|---|---|
| Motor (PWM/DIR) | 1 | `duty i16` | none |
| Encoder (quadrature) | 2 | none | `count i32, sample_offset_us u32` |
| Servo | 3 | `output_us u16, fallback_us u16` | none |

Before CONFIGURE, and whenever a side has no configuration, the layout is
**empty**: no channels, frames of 13 bytes each way. The empty image, and only
it, carries epoch 0.

### Command (DriveLink → aux)

```
ARM_GEN u16 | FLAGS u8 | FORCE_MASK u16 | EPOCH u16 | channel fields
```

| Field | Meaning |
|---|---|
| `ARM_GEN` | DriveLink's arm generation |
| `FLAGS` | bit 0: a mailbox exchange follows in this tick. Other bits reserved, 0. |
| `FORCE_MASK` | bit *i*: channel *i* is forced (motor PWM low). Bits past the last channel must be 0. |
| `EPOCH` | the configuration this command was built for |
| `duty` | ±32767 is ±1.0 duty; -32768 is malformed |
| `output_us` | the servo pulse to output now, 0 = no pulses |
| `fallback_us` | the pulse to output after a watchdog trip, 0 = no pulses |

### State (aux → DriveLink)

```
SESSION_ID u16 | EPOCH u16 | STATUS u8 | FAULT_MASK u16 | channel fields
```

| Field | Meaning |
|---|---|
| `SESSION_ID` | changes on every aux boot |
| `EPOCH` | the aux's active configuration, 0 = none |
| `STATUS` | bit 0 watchdog tripped; bit 1 unconfigured, set exactly when `EPOCH` is 0; bit 2 mailbox pending (the aux has a fragment to send). Other bits reserved, 0. |
| `FAULT_MASK` | bit *i*: channel *i* has a hardware fault. Bits past the last channel must be 0. |
| `count` | the encoder count |
| `sample_offset_us` | when the count was sampled, in µs after the start of the exchange before the one carrying this reply |

### Falling back to the empty image

Each side decodes a cyclic frame with its own layout and, if that fails, as
the empty image at the start of the buffer:

- DriveLink reading an empty reply learns that the aux has no configuration
  (it reset, or never had one) and starts the session.
- An aux reading an empty command learns that DriveLink has no session (it
  rebooted). The aux drops its configuration, puts every output in its off
  state and answers with the empty image, so both sides meet again.

## Mailbox

Mailbox frames are **32 bytes** both ways, a constant of the link version, so
HELLO can travel before any configuration. The 26-byte payload carries one
fragment:

```
FSEQ u8 | ACK u8 | MSG_ID u8 | INDEX u8 | LEN u8 | DATA[21]
```

| Field | Meaning |
|---|---|
| `FSEQ` | the fragment's sequence, 1..255 wrapping (never 0). 0: the frame carries no fragment, and `MSG_ID`, `INDEX`, `LEN` and `DATA` are 0. |
| `ACK` | the `FSEQ` of the last fragment this side accepted from its peer, 0 = none yet |
| `MSG_ID` | the message id, nonzero |
| `INDEX` | bits 0–6: the fragment's index in its message; bit 7: last fragment |
| `LEN` | data bytes used, 0..21. Every fragment but the last has 21. |
| `DATA` | message bytes, zero after `LEN` |

A message body is at most **1024 bytes** (49 fragments). An empty body is one
last fragment with `LEN` 0.

### Stop-and-wait

Each direction has one fragment in flight:

- A sender repeats its fragment, with the same `FSEQ`, until a frame from the
  peer carries `ACK` = that `FSEQ`; then it sends the next fragment with a new
  `FSEQ`.
- A receiver accepts a fragment whose `FSEQ` differs from the last it
  accepted, and acks it. A fragment with the same `FSEQ` is a duplicate: it is
  dropped and acked again.
- Fragments of a message arrive in index order. A fragment out of order (an
  index that does not follow, or another message's id) drops the partial
  message; it is still acked, so the sender moves on, and the request layer
  repeats the lost request.
- While a complete message waits to be taken, the receiver neither accepts nor
  acks new fragments, which holds the sender back.
- Because the aux prepares its mailbox reply before the exchange, a reply acks
  the previous mailbox request's fragment. A message moves one fragment per two
  mailbox exchanges.
- When either side restarts its session (a new `SESSION_ID`, or an empty
  command at the aux), both reset their streams. A restart in the middle of a
  message costs at most that message.

DriveLink starts a mailbox exchange while it has a fragment in flight, owes the
aux an ack, or sees "mailbox pending" in the state.

## Session messages

DriveLink sends every request; the aux answers each with exactly one response
whose id is the request's id with bit 7 set. The aux never sends a message on
its own. Request ids are `0x01`–`0x7E`. Bodies are decoded at their exact
length.

| Request | Id | Response | Id |
|---|---|---|---|
| HELLO | `0x01` | HELLO | `0x81` |
| CONFIGURE | `0x02` | CONFIGURE | `0x82` |
| START | `0x03` | START | `0x83` |
| COUNTERS | `0x04` | COUNTERS | `0x84` |
| any other id | | UNSUPPORTED: `request_id u8` | `0xFF` |

The session runs: HELLO, CONFIGURE, START, then cyclic exchanges with the new
layout and epoch. DriveLink restarts it when the state shows a new session id
or "unconfigured", or when a reply decodes only as the empty image.

### HELLO

The request body is empty. The response:

| Field | Meaning |
|---|---|
| `link_version u8` | the aux link version, 1 |
| `fw_major u16, fw_minor u16, fw_patch u16` | the repo `VERSION` it was built from |
| `build_id u32` | its build identity |
| `mcu u8` | 1 ESP32-S3, 2 STM32F411 |
| `unique_id_len u8`, `unique_id[len]` | the MCU's unique id, at most 16 bytes |
| `transport u8` | 1 SPI, 2 I2C |
| `program u8` | 0 app, 1 bootloader |
| `max_channels u8` | the most channels it serves, at most 16 |
| `max_command_bytes u16, max_state_bytes u16` | the longest cyclic frames it handles |
| `pin_count u8` | at most 48, then that many pin entries |

A pin entry: `code u8, flags u8, capability_count u8`, then up to 4
capabilities of `functions u8, peripheral u8, unit u8, channel u8`.

- `code`: an STM32 pin as `port << 4 | pin` (PA0 = 0x00, PB12 = 0x1C), an
  ESP32 pin as its GPIO number.
- `flags`: bit 0, unsafe at reset (pulled or driven during reset); the aux
  refuses outputs on it. Other bits reserved, 0.
- `functions`, a nonzero mask: bit 0 motor PWM, bit 1 motor DIR, bit 2
  encoder A, bit 3 encoder B, bit 4 servo PWM.
- `peripheral`: 1 GPIO, 2 timer (STM32), 3 MCPWM, 4 PCNT, 5 LEDC (ESP32).
  `unit` and `channel` name the instance (TIM2 channel 1 is unit 2, channel
  1); 0xFF means any, for peripherals routed through a pin matrix.

The largest HELLO is 949 bytes. The aux's transport pins are never listed.

### CONFIGURE

| Field | Meaning |
|---|---|
| `timeout_ms u16` | the effective watchdog timeout |
| `epoch u16` | the epoch START will switch to, never 0 |
| `count u8` | 1..16 channel records |

Each record is `class u8` and its body:

| Class | Body |
|---|---|
| Motor (1) | `pwm_pin u8, dir_pin u8, pwm_freq_hz u32` |
| Encoder (2) | `pin_a u8, pin_b u8, flags u8 (bit 0 pull-ups; others 0), glitch_ns u16` |
| Servo (3) | `pwm_pin u8, pwm_freq_hz u16` |

The aux checks every record before it changes anything and answers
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
| OutOfRange | 8 |
| TooManyChannels | 9 |

It holds the new configuration for START only if every channel is Ok.

### START

The request is `epoch u16` (never 0). The response is `epoch u16, result u8`:
0 Ok, 1 not configured, 2 epoch mismatch. On Ok the aux switches to the new
layout and epoch; every output stays off until commands with the current arm
generation release it.

### COUNTERS

The request body is empty. The response is eight `u32` counters since the
aux's boot: cyclic good, cyclic CRC errors, cyclic header errors (length,
version, kind, node id, malformed), cyclic epoch mismatches, mailbox good,
mailbox errors, mailbox duplicates, watchdog trips.

## Golden frames

Checked by the [protocol tests](../../protocol/test/).

| Frame | Bytes |
|---|---|
| Empty cyclic request, node 0, seq 0 | `01 01 00 00 00 00 00 00 00 00 00 03 63` |
| Empty cyclic reply of a reset aux, session 0x0042 | `01 81 00 00 42 00 00 00 02 00 00 58 54` |
| Cyclic request, node 0, seq 5, arm gen 2, mailbox follows, epoch 1; motor at duty -0.5, servo output and fallback 1500 µs | `01 01 00 05 02 00 01 00 00 01 00 00 C0 DC 05 DC 05 24 D3` |
| Idle mailbox request, node 0, seq 1, acking `FSEQ` 7 | `01 02 00 01 00 07`, 24 bytes of `00`, `FC 0F` |
