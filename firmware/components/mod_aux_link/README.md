# Aux link node and aux types

The `link.aux` module type: DriveLink's side of one auxiliary controller
("aux") on a bus; and the aux raw-I/O types that run on its channels. It runs the aux link session and its exchanges
([wire contract](../../../docs/protocol/aux-link.md),
[design](../../../plans/aux_controller/design.md) §4, §5, §6). Runtime settings
come from the type YAML; there is no Kconfig.

| Type | Generated reference | Definition | Registered by |
|---|---|---|---|
| `link.aux` | [link.aux.md](../../../docs/protocol/types/link.aux.md) | [YAML](../../../protocol/defs/link.aux.yaml) | native tests, vdev, `main` |
| `actuator.aux_pwm_dir` | [actuator.aux_pwm_dir.md](../../../docs/protocol/types/actuator.aux_pwm_dir.md) | [YAML](../../../protocol/defs/actuator.aux_pwm_dir.yaml) | native tests, vdev, `main` |
| `feedback.aux_quadrature` | [feedback.aux_quadrature.md](../../../docs/protocol/types/feedback.aux_quadrature.md) | [YAML](../../../protocol/defs/feedback.aux_quadrature.yaml) | native tests, vdev, `main` |
| `actuator.aux_servo_pwm` | [actuator.aux_servo_pwm.md](../../../docs/protocol/types/actuator.aux_servo_pwm.md) | [YAML](../../../protocol/defs/actuator.aux_servo_pwm.yaml) | native tests, vdev, `main` |

On the device, wire the node to `bus.spi` or `bus.i2c` and put the aux
types on the same loop. The node reserves its packed wire time with the bus
and supplies decoded-frame status for I2C recovery. Its RAM allowance
includes the link engine, its reusable cyclic reply decode storage, and the
I2C driver's per-node allocations.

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
  open-drain GPIO on the [ESP32-S3](../../platforms/esp_idf/module_adapters_idf/src/reset_line_idf.cpp), a fake natively (`src/native/`).
- The aux backends ([`backends.hpp`](include/mod_aux_link/backends.hpp),
  `src/backends.cpp`) and the aux types ([`types.hpp`](include/mod_aux_link/types.hpp),
  `src/aux_types.cpp`): see [The aux types](#the-aux-types) below.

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

Everything is bounded and allocation-free during a tick. The engine owns
the decoded HELLO, the CONFIGURE request and the mailbox endpoint. Its
allocation, including the hardware checker workspace, is counted when the layout starts.

## The session

- **New session.** From start, and after every restart, commands carry the
  new-session flag on the empty image until a reply echoes one; then the
  mailbox starts. Mailbox frames in replies before that are ignored: the aux
  prepared them before it reset its mailbox.
- **HELLO, CONFIGURE, START** over the mailbox, one request at a time. A
  request stalled for `kRequestStallExchanges` (16) mailbox exchanges is sent
  again (counted in `RequestRetried`). After the last request fragment is
  acknowledged, live gains and integrator reset get an extra aux control
  period rounded up to loop ticks. After `kRequestAttempts` (3) stalled sends
  the session restarts. Every CONFIGURE uses a new epoch.
- **The START switch.** After START Ok: one more command in the old layout
  without "mailbox follows", then the switch transfer, the first in the new
  layout and cyclic-only. Its reply was prepared in the old layout, so it is
  ignored. The link is `cyclic` at the first good reply in the new epoch.
- **No channels.** A node that no aux instance uses (5a, or a layout without
  aux types) skips CONFIGURE and START: it runs cyclic on the empty image
  after HELLO.
- **Board identity.** Before CONFIGURE, the node looks up the board ID from
  HELLO, checks its table hash and validates its channels as one node's layout.
  An unknown ID or hash mismatch raises `BoardMismatch`. Empty cyclic
  exchanges continue for diagnostics, with ARM blocked if channels are requested.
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
- **Closed loop.** The owning loop supplies the mode, setpoint and command
  counter through `setClosedLoopCommand()`. The engine sends the existing
  force bit when disarmed or forced. An arm or mode change sends a counter
  baseline until the expected cyclic reply echoes it. An arm boundary stays
  forced during this exchange. The engine then sends the latest input, so
  the first fresh receipt survives loss or delay of the boundary frame.
  `reading(channel).closed_loop` holds
  the latest basic or full telemetry. Its timestamp uses the exchange start
  because closed-loop telemetry carries no per-sample offset.
- **Gains and actions.** `setClosedLoopParams()` queues a complete snapshot.
  The engine stages all initial snapshots between CONFIGURE and START,
  including after an aux reboot. `closedLoopParamsPending()` remains set
  until the latest snapshot is acknowledged. The engine retries with the
  same token. `requestResetIntegrators()` queues one action per cyclic
  channel. A session loss cancels pending actions and restages gains.

The channel attach API the aux types use: an aux instance gets the
node through its `node` ref and `queryInterface(kNodeInterface)`
([`module.hpp`](include/mod_aux_link/module.hpp)), then calls
`engine().addChannel(config, owner)` in its `start()` (before the loops run),
writes its slots with `setDuty`, `setServoOutput`, `setServoFallback` (or
`setServo` for both) and `setForced` from any context, reads
`reading(channel)` and `channelResult(channel)` in the loop and
`channelFault(channel)` from any context, and keeps `lifetime()` to know
when the node is gone.

## The aux types

`actuator.aux_pwm_dir`, `feedback.aux_quadrature` and `actuator.aux_servo_pwm`
are the shared logic of `actuator.pwm_dir`, `feedback.quadrature` and
`actuator.servo_pwm` ([mod_motor](../mod_motor/README.md),
[mod_servo](../mod_servo/README.md); design §4.2) with their own traits and an
aux backend on one channel of the node their `node` ref names. They have their
twins' items with the same ids and names (so `controller.cascade_pid`, ROS
joints and the Tune page find them alike), plus `node`; their pin params are
plain u8 in the aux board's numbering, with 255 for unset. The node checks
them and their explicit units against the board reported by HELLO. The motor and encoder are
`realtime: required`, so their node's bus must be real-time; the servo runs on
any.

- **Start.** `open` binds the pins and the `node` ref, adds the channel
  (`addChannel`, its CONFIGURE record: pins, `pwm_freq_hz`, `pullup`,
  `glitch_ns`), then opens the backend. `InitFailed` stages: 1 a pin unset, 2
  the node unwired or not a `link.aux`, 3 the node refused the channel (16
  already). Channels are numbered in start order, which is layout order. A
  missing, silent or refusing aux never fails start.
- **Motor.** `write` stores the duty (`round(duty × 32767)`, ±32767) in the
  slot; `forceLow` and `releaseForce` set and clear the force bit. Every motor
  starts forced. The cap, invert, the reversal's zero tick and the force gate
  stay in the shared logic on DriveLink.
- **Encoder.** `SampleTiming::Measured`: the count from the latest good reply
  with its sample time on DriveLink's clock, not fresh on a lost cycle. After
  an aux reset or a new configuration (the node's reset count or epoch
  changed) the first sample continues the last count (an offset the backend
  keeps) and is a `restart`, so the estimator re-primes on it: the sample is
  its new base and the velocity starts again from 0 (design §4.6). Motion
  during the gap is lost.
- **Servo.** The output and the watchdog fallback (design §4.4) are the
  shared logic's 14-bit duty ticks converted to µs at `pwm_freq_hz`, each set
  apart (`setServoOutput`, `setServoFallback`: one CAS on the slot), so the
  monitor stopping the output and the loop moving the fallback never undo
  each other.
- **Faults.** A channel's fault bit in the reply is a write or read error
  (`channelFault`, atomic, safe from the monitor), so the shared logic raises
  its own `DriverFault` or `ReadFailed`. The bits clear when the session
  restarts or holds: while the link is down only `LinkDown` stands.
- **`ConfigRejected`** (latched, `blocks_arm`): raised in the backend's
  `poll()` (the loop, each tick) while the node's last CONFIGURE refused the
  channel; cleared once one accepts it, or when the instance goes. The node's
  `ConfigRejectReason` record and `last_refusal` give the reason, and its
  `LinkDown` stays raised.
- **Lifetime.** The core destroys instances in layout order, so the node goes
  before the aux instances that use it, and the servo logic stops its output
  from its destructor. Each backend holds the node's lifetime flag
  (`Node::lifetime()`) and touches the engine only while it is set.

Tests: the backends against the engine and aux_common over `FakeBus`
(`test_aux_types.cpp`), and the types end to end in a Core on `bus.sim`
(`test_aux_types_module.cpp`); vdev runs them with a plant
([vdev README](../../../host/vdev/README.md#aux-controllers)).

## Closed-loop controller

[`controller.aux_cascade_pid`](../../../docs/protocol/types/controller.aux_cascade_pid.md)
owns one combined PWM/DIR and quadrature channel on its `link.aux` node.
Configure the aux pin numbers, then save and reboot to create the channel.
The node and controller share a loop on either SPI or I2C. `control_hz`
sets the aux control timer. `telemetry` selects basic state or full PID
terms, including integrators. The DriveLink loop sets the bus rate.
Changing the control rate or telemetry while disarmed renegotiates the
node's CONFIGURE and restages gains for all its closed-loop channels.

The active input's receipt advances the command counter once per receipt
after the latest ARM or mode boundary. The core emergency-stop list
sets the channel's force bit from the monitor. The same aux watchdog and
output reversal rules apply as for a raw motor channel.

The controller publishes the last state, `state_age_us` (maximum with no
state from the current configuration), and `params_pending`. With basic
telemetry the PID term signals read zero once new state arrives. PARAM SET
answers when DriveLink applies the local value. The loop-context
`params_ready` action returns true when the link is cyclic and the latest
gain snapshot has been acknowledged. The `reset_integrators` action
queues one reset and returns Busy if the link is down or another reset
is pending.

The native suite checks descriptor parity, the force bit before loop
disarm, live reconfiguration and fresh receipts on both simulated buses.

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
