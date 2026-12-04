# Aux link node

The `link.aux` module type: DriveLink's side of one auxiliary controller
("aux") on a bus. It runs the aux link session and its exchanges
([wire contract](../../../docs/protocol/aux-link.md),
[design](../../../plans/aux_controller/design.md) §4, §5, §6). Runtime settings
come from the type YAML; there is no Kconfig.

| Type | Generated reference | Definition | Registered by |
|---|---|---|---|
| `link.aux` | [link.aux.md](../../../docs/protocol/types/link.aux.md) | [YAML](../../../protocol/defs/link.aux.yaml) | native tests; `main` and vdev from aux controller Phases 5c and 5b |

Diagnostic codes, stages and arguments are in [diag codes](../../../docs/protocol/diag-codes.md).

## Structure

- [`AuxLinkEngine`](include/mod_aux_link/engine.hpp) (`src/engine.cpp`): the
  protocol, pure C++ over the [bus API](../mod_bus/README.md). It knows nothing
  of the core; the native tests drive it against the aux's own common code
  (`test_aux_link_engine.cpp`, and the DriveLink half of the conformance
  suite, `test_aux_conformance.cpp`).
- The instance (`src/module.cpp`): binds the params and signals, calls the
  engine in its loop and turns the engine's state and events into diag codes.
- The NRST seam ([`reset_line.hpp`](include/mod_aux_link/reset_line.hpp)): an
  open-drain GPIO on the device (`src/idf/`), a fake natively (`src/native/`).

## The tick

`link.aux` is `realtime: any` and runs in its bus's loop (refs share a loop).
It opts in to the core's end-of-tick hook, so in each tick of that loop:

1. `tick()`: `poll` the reply of the exchange started last tick. A reply that
   did not finish, fails a check (length, version, kind, CRC, node id,
   payload) or does not echo the previous request's SEQ is a **lost cycle**:
   aux readings are not fresh this tick. An exchange the bus still has
   pending is a lost cycle (and `ReplyLate` once); it is polled again each
   tick, no new one starts until it ends, and its late reply is discarded.
2. The other instances of the loop tick (the aux types, Phase 5b).
3. `endTick()`: `start` the next cyclic exchange with this tick's commands.
   A mailbox frame goes in the same transfer when the previous command
   announced it (one tick ahead).

Everything is bounded and allocation-free. The decoded HELLO (952 bytes),
the CONFIGURE request (392) and the mailbox endpoint (about 2.1 KiB) live in
the engine object (about 4.7 KiB, on the heap at start), never on the loop's
stack.

## The session

- **New session.** From start, and after every restart, commands carry the
  new-session flag on the empty image until a reply echoes one; then the
  mailbox starts. Mailbox frames in replies before that are ignored: the aux
  prepared them before it reset its mailbox.
- **HELLO, CONFIGURE, START** over the mailbox, one request at a time. A
  request stalled for `kRequestStallExchanges` (16) mailbox exchanges is sent
  again (counted in `RequestRetried`); after `kRequestAttempts` (3) sends the
  session restarts. Every CONFIGURE uses a new epoch.
- **The START switch.** After START Ok: one more command in the old layout
  without "mailbox follows", then the switch transfer, the first in the new
  layout and cyclic-only. Its reply was prepared in the old layout, so it is
  ignored. The link is `cyclic` at the first good reply in the new epoch.
- **No channels.** A node that no aux instance uses (5a, or a layout without
  aux types) skips CONFIGURE and START: it runs cyclic on the empty image
  after HELLO.
- **Restarts.** A new aux session id (an aux reboot, the `AuxReset` record;
  during a hold the hold runs out first), and, while running, an empty or
  unconfigured reply after a good one in the new epoch or no good reply for
  the effective timeout, restart the session. A REJECTED or UNSUPPORTED
  answer, a refused channel or START, a HELLO, CONFIGURE or START response
  that does not decode (or carries another epoch or channel count), another
  link version or firmware VERSION, and a CONFIGURE, START or switch that
  finds the node armed hold the link down for `kRetryHoldUs` (1 s) on the
  empty image (an aux that ran a configuration drops it), then restart it.
- **Armed implies cyclic** (design §6.1, §6.3). Armed while the link is not
  cyclic (an ARM can race a session restart: the core checks `LinkDown`
  before the node raises it) reports `LinkLost` at every poll, so the device
  disarms. CONFIGURE, START and the switch happen only while disarmed: a
  HELLO answered while armed waits for the disarm before CONFIGURE.
- **Readings.** Encoder counts from the latest good running reply, with the
  sample time on DriveLink's clock: the start of the exchange whose request
  the aux answered, plus `sample_offset_us`. Fault bits per channel.
- **Commands.** Per-channel atomic slots (duty, servo output and fallback,
  force bits), written from any context; every motor starts forced. The arm
  generation steps at every arm.

The channel attach API for the aux types (Phase 5b): an aux instance gets the
node through its `node` ref and `queryInterface(kNodeInterface)`
([`module.hpp`](include/mod_aux_link/module.hpp)), then calls
`engine().addChannel(config, owner)` in its `start()` (before the loops run),
writes its slots with `setDuty`, `setServo` and `setForced`, and reads
`reading(channel)` and `channelResult(channel)` in the loop.

## Timeout

The aux watchdog timeout is `timeout_ms`, or with 0 (the default) the floor:
3 loop periods + 5 ms + the bus's estimate of one cyclic and one mailbox
exchange of this node's layout, rounded up to a millisecond, at most 1000 ms
(design §6.1). The `effective_timeout_ms` signal shows it. An explicit value
below the floor, or a floor above 1000 ms, raises `TimeoutTooShort`. A new
effective value (a loop rate or `timeout_ms` change, both locked while armed)
reaches the aux by a new CONFIGURE, sent once disarmed. The same timeout is
DriveLink's: no good reply for that long drops a running link.

## Diagnostics

| Code | When |
|---|---|
| `InitFailed` (record) | start: stage 1 the bus ref unwired or not a bus, 2 the bus refused the node id, 3 the NRST pin. A missing or silent aux never fails start. |
| `LinkDown` (latched, `blocks_arm`) | the link is not cyclic. Raised at start. |
| `LinkLost` (latched, `disarms`) | only while armed: the link not cyclic, the timeout, an aux reset, a dropped configuration, a reply in another epoch, or the watchdog flag in a reply to a command with the current arm generation (a stalled DriveLink loop; a cut request direction fails the SEQ rule and ends in the timeout). Cleared at the disarm (`onArmTransition(false)`), so ACK_FAULT can clear the Fault while `LinkDown` keeps ARM blocked. |
| `VersionMismatch` (latched, `blocks_arm`) | HELLO had another link version or firmware VERSION (`core_os::firmwareVersion()`); clears when one matches. |
| `TimeoutTooShort` (latched, `blocks_arm`) | as above. |
| `AuxReset`, `ConfigRejectReason` (records) | an aux reboot (the old and new session ids); a refusal (the channel's owner and `kind << 8 \| reason`, also the `last_refusal` signal). From the loop, which may be real-time: they come only on session transitions, and each code is capped at one per second; the rest count in `RecordsDropped`. |
| counters | `ReplyLate`, `ReplyCrcError`, `ReplyHeaderError`, `ReplyNodeIdError`, `ReplySeqError`, `BusError`, `RequestRetried`. |

Signals: the link state, good and lost cycles, the reply age, the effective
timeout, the aux's link version, firmware VERSION, build id, MCU, transport
and program from HELLO, its reset count and the last refusal.

## Rules

- **Paused actions.** The node calls `InstanceContext::refusePauseWhileArmed()`
  at start: while armed, the core refuses paused actions on its loop, since a
  pause stops the frames and every aux on the loop would trip
  ([core README](../core/README.md#parameter-staging-and-paused-actions)).
  Disarmed, a pause runs and the node keeps its session: the reply waiting
  from before the pause is accepted, and the aux's tripped watchdog clears at
  the next arm (a new arm generation).
- **NRST** is driven open-drain and held released (high-Z). Holding an aux
  in reset is for recovery (Phase 11).
- **Destruction** never touches the bus (see the bus API). The node clears
  its latched codes.
