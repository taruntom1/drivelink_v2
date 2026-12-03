# Aux firmware common

The target-independent part of the aux controller firmware
([design](../../plans/aux_controller/design.md) §7): pure C++20, namespace
`drivelink::aux_common`, CMake target `drivelink_aux_common` (on
`drivelink_protocol`). Every aux target builds it; the native tests are in
[`../test/native/`](../test/native/) (the `aux-native` check).

Phase 4a built the configuration and channel side below. The link slave
(transport interface, session, cyclic and mailbox replies) is Phase 4b.

## Rules

- No IDF, HAL, RTOS or OS headers, no clocks, logging, exceptions, RTTI or
  allocation. Time comes in as a `TimeUs`, a free-running u32 µs counter
  ([time.hpp](include/drivelink/aux_common/time.hpp)); spans compare across
  its wrap.
- Every call is bounded, so a target may call it from an interrupt. One
  context calls an object at a time; the target serializes (a spinlock, or
  one task).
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
2. the board has a pin for the class's main function (`UnknownClass`);
3. each pin: reserved (`PinConflict`), not in the table (`NoSuchPin`), used by
   an earlier accepted record or twice in this one (`PinConflict`);
4. an output (motor PWM and DIR, servo PWM) on a pin unsafe at reset
   (`UnsafePin`);
5. each pin serves its function (`PinFunction`);
6. the frequency or glitch filter within `limits` (`OutOfRange`);
7. a peripheral: `PeripheralBusy` or `FrequencyConflict`.

Peripheral rules: a fixed unit's channels share one frequency; a channel of
a fixed unit is taken once; an encoder takes one unit for both pins (A and
B must name the same fixed unit, or the same pool) and a fixed unit whole.
An encoder whose A and B can never share a unit gets `PinFunction` (a
property of the board); `PeripheralBusy` means a fitting unit exists but is
taken.
Pool units are numbered from 0 in the order taken; `freq_slot` names the
pool frequency a PWM channel shares. Units are picked greedily in record
order and each pin's capabilities in table order, so a request a smarter
search could fit may be refused; a refused record takes nothing.

## HAL ([hal.hpp](include/drivelink/aux_common/hal.hpp))

The virtual interface a target implements: open, write and close per
channel class, encoder reads, the driver enable and the straps. Opens leave
the output off and may fail (the channel gets its fault bit); closes leave
the pins as at reset; `motorWrite` writes DIR only with a nonzero
magnitude; at boot the enable is off.

## Watchdog ([watchdog.hpp](include/drivelink/aux_common/watchdog.hpp))

No valid command for the configured timeout trips it, once per loss. The
trip **latches** (STATUS bit 0): it releases only when a command carries an
arm generation strictly newer than the one at the trip (`armGenNewer`), or
when the aux drops its configuration (`disable()`, for the empty-image
transition: DriveLink rebooted and its generation restarted; it also
forgets the last generation seen). A new START keeps it. Every valid command, of either image, feeds it.

## Channel bank ([channel_bank.hpp](include/drivelink/aux_common/channel_bank.hpp))

`start(plan)` opens the plan's channels (closing the old ones), `stop()`
drops the configuration, `feed()` and `apply()` take a valid command,
`poll()` runs the watchdog and finishes reversals, `readEncoders()` fills
the state's counts. Safety rules (ask before changing one):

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
  the slowest motor.
- **Driver enable.** On only while configured, the latch clear and at
  least one motor released; switched on before a motor's PWM rises and off
  after every PWM is low.
- **Faults.** A channel that fails to open keeps its fault bit and stays off
  until the next START; it never toggles. A faulted encoder reads 0.
- `anyMotorReleased()`: the session refuses CONFIGURE and START while it
  holds (Phase 4b).
