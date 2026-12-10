# Auxiliary controller — Status

[Design](design.md) · [Implementation plan](implementation.md). Phases 0–8
were PRs into the `aux_controller` feature branch, which was promoted into
`main` early on 2026-12-10 (user decision) and retired. Phases 9–12 wait for
the STM32F411; each is now a PR into `main` from `aux_controller-phase-<N>`,
branched from `main`.

States: planned, in progress, in review, merged. A phase split into
sub-phases gets one row per sub-phase (`3a`, `3b`, …) in place of its own.

| Phase | Scope | State | PR |
|---|---|---|---|
| 0 | Path-filtered CI for aux PRs | merged | [#151](https://github.com/taruntom1/drivelink_v2/pull/151) |
| 1 | Link protocol library | merged | [#152](https://github.com/taruntom1/drivelink_v2/pull/152) |
| 2 | Transport spike (SPI and I2C) | merged | [#155](https://github.com/taruntom1/drivelink_v2/pull/155) |
| 3 | Core hook and shared logic | merged | [#156](https://github.com/taruntom1/drivelink_v2/pull/156), review follow-up [#157](https://github.com/taruntom1/drivelink_v2/pull/157) |
| 4a | Aux firmware common: config and channels | merged | [#158](https://github.com/taruntom1/drivelink_v2/pull/158) |
| 4b | Aux firmware common: link slave | merged | [#159](https://github.com/taruntom1/drivelink_v2/pull/159) |
| 5a | DriveLink bus API, link.aux node and bus.sim | merged | [#160](https://github.com/taruntom1/drivelink_v2/pull/160) |
| 5b | Aux raw-I/O types and vdev | merged | [#163](https://github.com/taruntom1/drivelink_v2/pull/163) |
| 5c | SPI and I2C buses on the device | merged | [#165](https://github.com/taruntom1/drivelink_v2/pull/165) |
| 6 | ESP32-S3 aux target | merged | [#167](https://github.com/taruntom1/drivelink_v2/pull/167), review follow-up [#168](https://github.com/taruntom1/drivelink_v2/pull/168) |
| 7 | Two-devkit HIL (first bring-up) | merged | [#185](https://github.com/taruntom1/drivelink_v2/pull/185) |
| 8a | Closed-loop wire codecs | merged | [#188](https://github.com/taruntom1/drivelink_v2/pull/188) |
| 8b | Closed-loop aux runtime and S3 timing | merged | [#190](https://github.com/taruntom1/drivelink_v2/pull/190) |
| 8c | DriveLink and host integration | merged | [#193](https://github.com/taruntom1/drivelink_v2/pull/193) |
| 8c follow-up | Review fixes and disarmed stack checks | merged | [#197](https://github.com/taruntom1/drivelink_v2/pull/197) |
| 9 | STM32F411 target | paused (no F411 yet) | |
| 10 | Aux bootloader and updates (the next core version) | paused (no F411 yet) | |
| 11 | ROM recovery | paused (no F411 yet) | |
| 12 | Three-microcontroller HIL and powered closed-loop acceptance | paused (no F411 or RP2350 yet) | |
| Promote | `aux_controller` → `main`, early, after Phase 8 | merged | [#221](https://github.com/drivelinkorg/drivelink_v2/pull/221) |

## Handoffs

One short note per finished phase or sub-phase: what later phases can now
use (with links to the component READMEs that define it), known limits, and
deviations from the design. See Continuity in the
[implementation plan](implementation.md#continuity).

**Phase 0 (CI filter).** A PR into `aux_controller` runs only the CI jobs
whose checks its commits touch, plus the jobs those need; everything else
runs every job. `python tools/validate.py --affected origin/aux_controller`
shows the selection locally (committed changes only). How it works:
[docs/development.md, CI](../../docs/development.md#ci-githubworkflowsciyml).
A phase that adds a check or CI job (4, 6, 9) lists the job and its checks
in `CI_JOBS` in `tools/validate.py`, and a new job gets `needs: changes` and
the `if:` gate; `CiJobsTest` fails until the table and `ci.yml` agree.
Limits: a change under `.github/` or to `tools/validate.py` selects
everything, and a matrix job runs whole. No deviation from the design.

**Phase 1 (link library).** The aux link v1 is in `protocol/` as
`drivelink::protocol::aux_link`, part of `drivelink::protocol`: frame codec,
channel model and layouts, cyclic command and state codecs with the
empty-image fallback and `armGenNewer()`, 32-byte mailbox frames with a
`MailboxEndpoint` that keeps a window of two fragments, and the HELLO,
CONFIGURE, START, COUNTERS, REJECTED and UNSUPPORTED bodies with the request
stall and attempt constants. The contract is [docs/protocol/aux-link.md](../../docs/protocol/aux-link.md);
the source map is in the [protocol README](../../protocol/README.md). Limits:
16 channels per aux, 48 pins with 4 capabilities each in HELLO, messages up
to 1024 bytes, one mailbox message in flight per direction. No timing, retry
or watchdog logic: the session state machines are Phases 4 and 5. Deviations
from the design, all now in design §5.2–5.6: HELLO is requested by DriveLink
(the aux never pushes); an empty image is a one-time session transition; a
new-session flag (cleared when a reply's SEQ echoes it) resets the aux's
mailbox streams; the mailbox exchange is announced one tick ahead; the
watchdog trip latches until a newer arm generation; REJECTED and the request
timeout are defined; `sample_offset_us` is from the previous cyclic
exchange. These came from the PR #152 review (Phase 1 section of the plan,
"Review decisions").

**Phase 2 (transport spike).** Measured on two S3 devkits; numbers and
method in [phase-2-results.md](phase-2-results.md), the decisions in the
Phase 2 section of the plan. What later phases can use: the spike app
[`firmware/test/aux_link_spike/`](https://github.com/taruntom1/drivelink_v2/tree/edd374eefc2ac45ae1171ba26bca6c54be4be4a7/firmware/test/aux_link_spike)
(built by hand, outside every check), whose `i2c_ll_slave.cpp` is the seed of
Phase 6's I2C slave and whose `spi_master.cpp`/`spi_slave.cpp` show the IDF
calls `bus.spi` and the S3 SPI slave need. Deviations from the design, now in
design §5.4, §5.6, §5.7 and §13 and in `docs/protocol/aux-link.md` (frames
unchanged, link still v1): the mailbox frames are **packed** into the
announced tick's cyclic transfer on SPI and I2C (no back-to-back transfer,
and no more §5.4 "the mailbox exchange replaces the cyclic one" fallback);
the I2C exchange start is the first request byte minus two byte times; the
S3 I2C slave is register level and resets its peripheral after every
transfer that touched it (driver v2 never recovers from a partial read);
`bus.i2c` re-creates its bus when every node replies badly after a
recovery (the S3 master's zero reads). An independent review before the
PR led to fixes and re-runs (the plan's "Independent review" bullet).
Limits: no real shared I2C bus (no breadboard; Phase 9), internal pull-ups
only, jumper wires, the slave's own SCL-low timeout not exercised, a packed
transfer the aux didn't expect not tried (design §13).

**Phase 3 (core hook and shared logic).** No behaviour change for existing
types; the descriptor hash is unchanged. What later phases can use:
- The core's opt-in **end-of-tick hook**: `Instance::endTick`, enabled at
  start with `ctx.wantEndTick()`; called in tick order after every module
  tick, never on a paused tick. The **emergency-stop flag**: a type YAML's
  `emergency_stop: true` (implicit for `actuator.*`) puts a type on the
  core's emergency list (`TypeDesc::emergency_stop`). Both in the
  [core README](../../firmware/components/core/README.md) and
  [definitions.md](../../docs/protocol/definitions.md).
- Pure libraries for the aux targets: [`cascade`](../../firmware/components/cascade/README.md)
  (the `controller.cascade_pid` logic; the caller decides freshness) and
  [`velocity_estimator`](../../firmware/components/velocity_estimator/README.md)
  (with `skip()` for a stale sample under nominal timing).
- Shared logic behind traits: `createPwmDir`/`createQuadrature`
  (`mod_motor/shared_logic.hpp`, [mod_motor README](../../firmware/components/mod_motor/README.md))
  and `createServoPwm` (`mod_servo/shared_logic.hpp`,
  [mod_servo README](../../firmware/components/mod_servo/README.md)). A
  traits struct names the item ids, the diag codes and an `open` that binds
  the type's own hardware params and opens its backend.
- The encoder seam: `QuadratureCounter::read(QuadratureSample&)` (count,
  time, fresh) and `timing()` Nominal/Measured. `ServoOutput::setFallback`
  (no-op locally).

Deviation from the plan: `setFallback` is called from the owning loop only
(end of tick, arm transition, action; when the value changed), not from the
monitor, so a monitor call can't race a loop call and leave a stale park
pulse; design §4.2 says so. Limits: the second instantiation is proved only
with test traits; Phase 5 runs the full suites on the aux types. No bench
check (device behaviour unchanged, the native suites prove it).

**Phase 3 review follow-up (PR #157).** Merged after Phase 3: a measured
encoder sample not after the previous one rebases the estimator
(`VelocityEstimator::rebase`); `ServoOutput::setFallback` backends start at
0 and keep the value in an atomic; a disarmed `hold_park` servo's
`DriverFault` holds while its park write fails (safety rule, user decision).
Record in the Phase 3 section of the plan.

**Phase 4a (aux common: config and channels).** `aux_controller/common/`
(`drivelink::aux_common`, CMake `drivelink_aux_common`), pure C++20 without
extensions, and the `aux-native` check (in `quick`, CI `native-tests`). What
later phases can use, all in the [common README](../../aux_controller/common/README.md):
- `Board` and `checkBoard()`/`nodeId()`: a target's board file (transport,
  base node id and up to 3 straps, reserved pins, pin table, peripheral
  pools, limits).
- `checkConfigure()`: the CONFIGURE dry run (every record, data-driven
  pools, greedy) giving a `ConfigureResponse` and a `Plan`;
  `configureNodeValid()` for the timeout (1–1000 ms; refuse the whole
  request otherwise).
- The virtual `Hal` and its rules (Phase 6 and 9 implement it).
- `Watchdog` and `ChannelBank` (`start`, `stop`, `feed`, `apply`, `poll`,
  `readEncoders`, `anyMotorReleased`, `watchdogTripped`, `faultMask`): the
  safety rules of design §4.4 and §6.1.
Deviations from the design, now in design §6.1 and §13 and in
`docs/protocol/aux-link.md` (no frame change, link still v1; user decisions
2026-12-03): the watchdog latch also clears when the aux drops its
configuration; the aux refuses CONFIGURE and START while a motor is
released; an unexpected packed transfer is ignored and counted. An
independent review before the PR led to fixes (the plan's "Independent
review" for 4a): stricter `checkBoard`, the first motor output after START
waits a PWM period, the watchdog forgets the old generation on a dropped
config. Limits: no
link code yet (4b); the dry run is greedy, so a request a search could fit
may be refused; the library builds only as plain CMake (Phase 6 adds the
IDF component).

**Phase 4b (aux common: link slave).** Finishes `aux_controller/common/`
(`drivelink::aux_common`) and adds the shared test library
[`aux_controller/test/support/`](../../aux_controller/test/support/README.md)
(`drivelink::aux_test_support`). What later phases can use, all in the
[common README](../../aux_controller/common/README.md):
- `transfer.hpp`: `TransferGeometry`, `transferGeometry()`, `packReply()`,
  `packRequest()` and `PreparedReply` (`tx`, `rx_capacity`, `packed`) for SPI
  4-byte padding to `L` and I2C concatenation (max 176 bytes).
- `LinkSlave` (`link_slave.hpp`): passive pull-model slave engine (`init`,
  `onTransfer`, separate-frame `onCyclic`/`onMailbox`, `poll`,
  `preparedReply`, `counters`, `stats`) serving `HELLO`, `CONFIGURE`, `START`,
  `COUNTERS`, `REJECTED` (`Malformed` and `WrongState` while
  `anyMotorReleased()`), and `UNSUPPORTED`, driving `ChannelBank` and
  `MailboxEndpoint` with `sample_offset_us` relative to the previous cyclic
  exchange start.
- `drivelink::aux_test_support`: `FakeBus` (SPI full-duplex with RX capacity
  cap and zero-fill; I2C write-then-read with NACK, partial read, stuck bus,
  multi-slave isolation; one-shot and persistent fault injection), `FakeHal`
  and `test_boards`, plus the aux half of the SPI/I2C conformance suite in
  `aux_controller/test/native/tests/test_conformance.cpp`.
Clarification / deviation from the design, now in design §5.5 and
`docs/protocol/aux-link.md` (no wire change, link still v1; user decision
2026-12-03): **deferred wire-layout switch at START** — on `START` (`Ok`)
channels open immediately (outputs off) while replies stay on `L_old` so
`StartResponse` rides at `L_old` until the first valid command with `L_new`
and `new_epoch` arrives (and retried `START` with the same pending epoch is
idempotent `Ok`). Limits: no target drivers or DriveLink side yet (Phases 5
and 6); unexpected packed transfers are counted locally in `LinkSlave::stats()`
rather than on the wire `COUNTERS`.
Independent review of PR #159 (2026-12-03), fixed in the same PR with the
user's decisions (safety and link rules asked first):
- A DriveLink reboot during a pending first START could get START Ok for a
  new CONFIGURE with the same epoch while the aux kept the old plan, so it
  drove DriveLink's motor duties as servo pulses. Now START applies a newly
  accepted CONFIGURE first, any `kNewSession` command drops a started
  configuration (and its latch), and CONFIGURE refuses a running or started
  epoch (REJECTED, wrong state).
- A wrong-epoch command no longer feeds the watchdog (it fed it before, so a
  motor could hold its duty forever).
- `now` slightly behind the last feed tripped and latched the watchdog
  (u32 underflow): `hasElapsed()` now reads a span of 2^31 µs or more as
  negative, `sinceUs()` gives 0.
- The spec now says how DriveLink switches after START Ok (one old-layout
  command without "mailbox follows", then a cyclic-only switch transfer
  whose reply it ignores; it ignores old-layout channel fields and fault
  bits until then), so no mailbox frame is lost at a START.
- HELLO's frame limits are validated at `init()` (`BoardError::FrameLimits`)
  and enforced at CONFIGURE (`checkFrameLimits()`, `TooManyChannels`); every
  non-accepted CONFIGURE drops a held plan; a late START retry for the
  running epoch answers Ok; `init()` restarts every counter; the reply
  storage is zero up to `rx_capacity`; calls that open channels run where
  `Hal` allows it (task context), output-only calls may run in an interrupt.

**Phase 5a (bus API, `link.aux` node and `bus.sim`).** DriveLink's side of
the aux link, run natively against the aux's own common code. What later
phases can use:
- The bus API ([mod_bus README](../../firmware/components/mod_bus/README.md),
  `mod_bus/bus.hpp`): `attach`, `start(node, tx, rx_len)`, `poll(node)` with
  the exchange's start time, `exchangeTimeUs()`, `framing()`, through
  `queryInterface(kBusInterface)`. `detach` only when a node's own start
  fails: the core destroys instances in layout order, so nothing calls its
  bus or node from a destructor.
- `bus.sim` (0x42, `mod_bus/src/sim/`, native only): an aux_common
  `LinkSlave` per attached node on a built-in S3-like board (GPIO 1..18);
  node ids 0..15 (SPI) or 0x08..0x17 (I2C); live `present_mask` and
  deterministic `loss_permille`; `simChannel()` / `setSimEncoder()` for a
  plant, safe from its thread. Allocation-free in the loop.
- `link.aux` (0x48, [mod_aux_link README](../../firmware/components/mod_aux_link/README.md)):
  the pure `AuxLinkEngine` and the instance; signals of design §4.1; diag
  codes `InitFailed`, `LinkDown`, `LinkLost`, `VersionMismatch`,
  `TimeoutTooShort`, the `AuxReset` and `ConfigRejectReason` records (one per
  second per code, the rest in `RecordsDropped`) and seven counters. The
  channel attach API for 5b: `Node` (`kNodeInterface`) → `engine()`:
  `addChannel(config, owner)` at start, atomic `setDuty`/`setServo`/
  `setForced` (motors start forced), `reading()` and `channelResult()`.
  Armed implies cyclic: armed while not cyclic is `LinkLost`, and
  CONFIGURE, START and the switch run only disarmed. A `Pending` exchange is
  polled again each tick; no new one starts until it ends.
- The pause rule (core): `InstanceContext::refusePauseWhileArmed()`; the
  node calls it.
- `core_os::firmwareVersion()` (the app description's version on the
  device, settable natively) for the HELLO check.
- The transfer geometry is `protocol/aux_link/transfer.hpp`, shared by both
  ends (aux_common re-exports it). The firmware native build links
  `drivelink::aux_common` and `drivelink::aux_test_support`; `native`'s
  inputs include `aux_controller`.
- Tests: `test_aux_link_engine.cpp` (LinkSlave over FakeBus and a scripted
  aux), `test_aux_link_module.cpp` (a Core with `bus.sim`),
  `test_aux_conformance.cpp` (the DriveLink half of the conformance suite).
Deviations from the plan (no wire change, link still v1): a node without
channels skips CONFIGURE and START and runs cyclic on the empty image after
HELLO (so `bus.sim` + `link.aux` alone reach cyclic and arm); a new aux
session id restarts the session in any phase after the new-session
handshake; a refusal or a bad HELLO holds the link down 1 s on the empty
image before a new session; a stalled request whose send is still in flight
is not resent (the window keeps going back) but counts as an attempt; the
aux-reset and dropped-configuration checks run before the SEQ rule (a
rebooted aux echoes none of our requests); `bus.sim`'s I2C node ids start at
0x08. The session rules are in `docs/protocol/aux-link.md` ("DriveLink's
side"). Limits: no
type is registered on the device; nothing drives NRST yet (held released);
COUNTERS is not requested.

**Phase 5b (aux raw-I/O types and vdev).** `actuator.aux_pwm_dir` (0x24),
`feedback.aux_quadrature` (0x25) and `actuator.aux_servo_pwm` (0x26): the
Phase 3 shared logic with aux backends on a `link.aux` node's channels. What
later phases can use, all in the [mod_aux_link README](../../firmware/components/mod_aux_link/README.md)
("The aux types"):
- The types: their twins' items and ids plus a `node` ref (`ref: link`), aux
  pins as plain u8 (255 unset), `ConfigRejected` (latched, `blocks_arm`);
  channels in layout order. Registered in the firmware (they fail start
  until 5c registers `link.aux`) and in vdev.
- The aux backends (`backends.hpp`): motor duty slot and force bit; encoder
  `Measured` with its count continued across an aux reset or a new epoch
  (`QuadratureSample::restart` re-primes the estimator: new base, velocity 0); servo output and
  fallback in µs, set apart (`setServoOutput`/`setServoFallback`, one CAS).
  Fault bits are write/read errors (`channelFault`, atomic), cleared when
  the session restarts or holds.
- The seam hook `poll()` on `PwmDirOutput`, `QuadratureCounter` and
  `ServoOutput` ([mod_motor](../../firmware/components/mod_motor/README.md),
  [mod_servo](../../firmware/components/mod_servo/README.md)): once per tick
  from the loop.
- `Node::lifetime()`: the core destroys the node before its aux instances;
  a backend checks the flag before touching the engine.
- vdev: `bus.sim`, `link.aux` and the aux types, and a plant (the k-th
  encoder follows the k-th motor; [vdev README](../../host/vdev/README.md#aux-controllers)).
  `host-aux` (`host/test/aux_smoke.py`), an agent scenario
  (`scenario_S_aux_layout`) and a ROS integration variant
  (`IntegrationAux`) run them.
- The native recording diag sink preallocates 4096 reports: a Core test may
  expect the node's records with the node on a real-time loop.
Deviations from the design, now in design §4.2 and §4.6 (no wire change,
link still v1): the `poll()` hook and `restart` flag; a new configuration is
treated as an encoder restart like an aux reset; the servo half setters and
the lifetime flag. Limits: no bare-board check (the device only lists the
types; 5c runs them); servo pulses have no plant in vdev.

**Phase 5c (SPI and I2C buses on the device).** `bus.spi`, `bus.i2c` and
`link.aux` are registered. The [bus README](../../firmware/components/mod_bus/README.md)
covers the shared I2C port pool, the packed-exchange budget, SPI CS timestamps,
and I2C recovery. I2C estimates use 130 µs of fixed overhead; ESP-IDF groups
NACK, timeout and arbitration loss in the synchronous aborted status. The
core checks real module runtime before end-of-tick bus exchanges and counts
per-module RAM allowances. All seven local software checks passed at
`6665155`. Phase 7 picks up the approved-GPIO bare-board run and the
responding-aux timing and recovery checks from the [hardware checklist](../hardware-checklist.md#aux-bus-bring-up-phase-5c-and-7).

**Phase 5c independent review update (PR #165).** Bounded reply windows
follow I2C aborts and open-drain bus clears. An absent address cannot hold
the window open, and any valid reply cancels re-creation. The overload
condition is sampled while armed and clears after a second of in-budget
ticks. The bench smoke isolates each transport and saves a recovery record.
The seven-check gate passed at `f71b205`. Phase 7 verifies held lines
and recovery diagnostics. Phase 12 captures clear pulses at the pins.
Review of IDF 5.5.2 found that the S3 fallback resets peripheral
registers on transfer errors, so the
cause of the zero reads observed in Phase 2 remains unproven.

**Phase 6 (ESP32-S3 aux target).** The aux firmware runs on an S3:
`aux_controller/targets/esp32s3`, an ESP-IDF project, its rules and drivers
in its [README](../../aux_controller/targets/esp32s3/README.md). What later
phases can use:
- `aux_controller/common` is an IDF component (as `protocol/`); the `Hal`
  rule now lets opens and closes allocate (START and dropped
  configurations only; [common README](../../aux_controller/common/README.md)).
- The devkit board files (`boards/devkit.hpp`): SPI on GPIO 10-13, node id
  0; I2C0 on 4/5, 0x28 plus straps on 15/16; driver enable 14; 18 channel
  pins, both buses' pins kept out so one devkit sits on both buses. A Kconfig
  choice picks one; `sdkconfig.board_i2c` the I2C one.
- The SPI slave (IDF `spi_slave`, DMA sized to `rx_capacity`, NSS-edge
  start), the register-level I2C slave (from the spike; non-blocking reload,
  20 ms bus release, first-byte start with fallback), one link task with a
  1 kHz poll on the task watchdog, and console stats every 5 s.
- Pure parts tested in `aux-native` (`test_s3_target.cpp`): the boards
  against `checkBoard` and DriveLink's S3 pin policy, the identity helpers,
  the exchange-start estimates and the HAL conversions. The `aux-s3` check
  builds both boards, in its own CI job; `tools/version.py` covers it.
- The Phase 2 spike is deleted; its links point at `edd374e`.
Deviations from the plan: the link task is on the task watchdog (a hang
resets the aux, outputs back to reset state); the console is UART0 on the
CH343 (COM5), not USB-Serial-JTAG; a single-app partition table; `native` no
longer selects on the aux target or `test/native`. No wire or safety-rule
change. Limits: no link exercised yet (Phase 7); on SPI a reply rebuilt
between exchanges (the watchdog latch) goes out one exchange late, as the
queued one can't be recalled; the I2C sample offsets assume the board's
400 kHz; a reversal's zero may last up to one 1 ms poll longer than its PWM
period. Bench: both builds booted on the COM5 devkit (hardware log
2026-12-05), left on the SPI build.

**Phase 6 review follow-up.** After the merge, an independent review led
to a follow-up PR (user decisions 2026-12-05, record in the Phase 6 section
of the plan): a 1 s task watchdog bounds a hung link task; the aux logs only
warnings after boot, so channel opens at START don't stall the link past its
watchdog; `ChannelBank::poll` latches a settled zero, so a motor idle at zero
for over ~36 min still drives at once ([common README](../../aux_controller/common/README.md));
the I2C `leftover` count and a request race are fixed; the driver enable
needs a board pull-down until the HAL drives it.

**Phase 7 (two-devkit HIL).** The [bench runner](../../docs/bench.md#auxiliary-controller-phase-7)
saves the pre-test layout, restores it on exit and writes per-case
evidence. The two-devkit gate passed with 10,350 good SPI exchanges at
10 MHz / 1 kHz and 10,004 good I2C exchanges at 100 kHz / 50 Hz,
zero steady-state losses or overruns in both windows. Both I2C straps
passed the absent-peer baseline. Request interruption passed on both
buses. Unloaded SPI ROS published 100 Hz joint state with a zero
velocity command and disarmed on teardown. COM3 returned to Windows in
its original disarmed layout, and COM5 was restored to production SPI.
Phase 12 carries digital capture and controlled faults. The 400 kHz
I2C retest with external pull-ups and powered actuator checks remain
in the equipment-dependent follow-up. See the
[test results](../hardware-log.md) and [follow-up criteria](../hardware-checklist.md#aux-equipment-dependent-follow-up).

**Phase 8a (closed-loop wire codecs).** Both peers build aux link v2.
The [wire contract](../../docs/protocol/aux-link.md) defines the closed-loop
CONFIGURE record, basic and full cyclic images, and gain and integrator-reset
mailbox transactions. The [common firmware](../../aux_controller/common/README.md)
refuses CONFIGURE for the class until 8b implements it. The protocol
ceilings are 157 command and 241 state bytes. The S3 I2C profile advertises
a 160-byte state ceiling so packed replies fit its buffer. The disarmed
regression covered the existing channels on both buses, with a clean I2C
retry after two lost replies. See the [bench log](../hardware-log.md).

**Phase 8b (closed-loop runtime and timing).** The
[aux runtime](../../aux_controller/common/README.md#closed-loop-channels)
resolves each motor and encoder together and runs the shared controller.
The [S3 target](../../aux_controller/targets/esp32s3/README.md) serves
independent 125–1000 Hz control rates and reports missed ticks and lateness.
The [link engine](../../firmware/components/mod_aux_link/README.md#the-session)
handles initial gains, live acknowledgements and resets, telemetry and
arm/mode boundaries acknowledged by the cyclic SEQ echo. Native SPI and
I2C conformance covered lost boundary frames and session recovery. The
seven-check gate passed at `f53ed67`, and the disarmed two-devkit
regression passed on both buses. S3 timing under load
and powered motion checks remain in Phase 8c. See the
[bench log](../hardware-log.md).

**Phase 8c (DriveLink and host integration).** The
[`controller.aux_cascade_pid`](../../firmware/components/mod_aux_link/README.md#closed-loop-controller)
type runs on hardware and vdev. It uses the core emergency-stop list,
acknowledges gain snapshots and can change rate and telemetry while
disarmed. Tune, Identify and CLI testgen wait for gains by descriptor name.
Native, vdev, agent and ROS tests passed. The disarmed smoke restored both
original images and the saved layout after clean steady SPI and I2C windows.
The [powered gate](../hardware-checklist.md#powered-closed-loop-acceptance-phase-12)
is scheduled for Phase 12 before promotion.

**Phase 8c review follow-up.** The reply decoder uses per-node scratch, and
live requests allow an aux control period after the final fragment is
acknowledged. Windows tick captures identified expected reversal blanking
after encoder sample bursts in the desktop plant. The smoke now uses a 5 Hz
encoder filter and the original five-sample velocity check. COM4 stack
logging was confirmed on the running board. The closed-loop SPI/I2C bench
and its 4,096- and 3,072-byte stack checks remain
[pending](../hardware-checklist.md#closed-loop-disarmed-follow-up-phase-8c).

## Notes for later phases

- **Multi-controller support (planned 2026-12-10,
  [design](../multi_controller/design.md), [roadmap](../multi_controller/roadmap.md)).**
  - The F411 builds on the shared `firmware/platforms/stm32/` and the Arm
    toolchain and `vendor/` from whichever of Phase 9 and multi-controller
    M6 lands first.
  - Board data moves to `hwcaps/` (YAML, with generated MCU tables), and
    `aux_common::Board` moves onto it (multi-controller M3 and M4b).
  - The aux HELLO names the board id and table hash instead of a pin table,
    with an aux link bump (M4b).
  - The bootloader's pure part is shared with the H723 bootloader (M9).

  Phases 9 and 10's scopes in the implementation plan say so.

- **Early promote (2026-12-10).** The user promoted `aux_controller` into
  `main` after Phase 8, with HIL automation A1–B1 already merged into it, so
  that new work (multi-controller support) starts from one trunk. The
  promote PR merged `main` (the declarative-config CLI, #219) first. What
  changed for the remaining phases:
  - Phases 9–12 branch from `main` and open their PRs into `main`. There is
    no sync step. The `aux-phase` skill and the implementation plan's
    workflow say so.
  - The Phase 0 path filter is permanent on `main` (`--affected`, `ci:full`),
    so the promote scope's "remove the filter" no longer applies.
  - The promote happened before Phases 9–12 and their bench gates. `main`
    carries the S3 aux; the F411 target, the aux bootloader, ROM recovery and
    the Phase 12 powered acceptance are still to come.
  - Phase 12's capture and fault-injection fixture is the RP2350 of HIL
    automation, not the STM32H723 (user decision, 2026-12-10). The H723 is
    freed for other work.

- Nothing in the repo may be named `aux` (with or without an extension):
  Windows reserves the name and Git for Windows refuses the path.
- Phases 8b and 8c: for one closed-loop channel at 100 kHz, the I2C budget
  estimates 10.78 ms for a packed basic exchange and 14.38 ms for full.
  Either exceeds the bus's half-period allowance at the Phase 7 jumper
  rate of 50 Hz. Choose the bus loop rate with the packed telemetry geometry
  and the measured harness capability. The aux control timer is independent.
- 2026-12-02: the plan was redone for the transport-agnostic design (SPI and
  I2C built and tested together) and closed-loop aux motors. Every phase is
  still planned; nothing from the old SPI-only plan was implemented.
- Phases 5 and 8: ROS `mapping.cpp` finds controllers by item name
  (checked 2026-12-02); only the GUI gallery sample and tests name
  `controller.cascade_pid`. The Tune page needs more than names: it picks
  controllers by `testgen`-flagged inputs and groups `tune`-flagged gains by
  name prefix, and identify needs `<prefix>.kp/.ki` and signal units, so
  Phase 8 copies flags, units and ranges too. The CLI motor smoke's
  `--modules real` names `actuator.pwm_dir` and `feedback.quadrature`
  (host/README.md). Re-check all of these when the types land.
- The promote PR removes Phase 0's CI filter: see the Promote scope, which
  Phase 0 updated to name everything it added.
- Phase 0's own PR changes `.github/` and validate.py, so its CI ran every
  job. Phase 1's PR #152 was the first filtered run: a `protocol/` change
  selected every job but `guide-preview`, which showed skipped.
- Phase 0's local gate: the three Docker checks (`ros-jazzy`, `ros-deb`,
  `ros-deb-install`) could not run (Docker not running) and were left to CI.
  The guide check needs `build/guide-venv` in each worktree
  (docs/development.md, "Build and preview the user guide").
- Phase 9 must route the F411's link on the ROM bootloader's pins for each bus
  (AN2606), or Phase 11 can't recover it.
- Phase 1 edited the Phase 2 scope (the one-tick-ahead mailbox back to back
  on both buses, `sample_offset_us`), the Phase 4 scope (the one-time
  empty-image rule, the new-session stream reset, the latched watchdog, the
  sequence rule, REJECTED) and the Phase 5 scope (the session transitions,
  the new-session flag, request retries, REJECTED, the sequence rule, the
  stack budget).
- Phases 2 and 5: with the window of two a mailbox message moves one 21-byte
  fragment per mailbox exchange. A full HELLO (949 bytes, 46 fragments) takes
  about 48 mailbox exchanges: ~50 ms at 1 kHz, ~0.5 s on I2C at 100 Hz.
  The spike had no session code to judge it; see the Phase 7 note.
- Phase 2 (2026-12-03) edited the Phase 4 scope (packed replies), Phase 5
  (`bus.spi` CS-edge start and packed mailbox; `bus.i2c` timeout of at least
  two ticks, call time + 33 µs, packed mailbox; conformance cases), Phase 6
  (the register-level I2C slave, deleting the spike) and Phase 9 (the
  shared-bus checks the spike couldn't do, the F411's first-byte rule).
- Phase 5: the IDF I2C master rounds its timeout down to 10 ms ticks; a
  10 ms timeout gave failures and 2–4 ms stalls that changed per boot. Pass
  `msToTicksCeil(timeout) + 1` ticks, as `imu.bno055` does. Transfers take
  the bit estimate plus 100–130 µs: use that as the I2C fixed overhead in
  the bus budget. The S3 SPI master's queue and fetch cost 5 and 2.5 µs (max
  20 and 8) in a real-time task; queue to CS edge 26–27 µs.
- Phase 6: the S3 I2C slave resets its peripheral (`i2c_ll_reset_register`
  and reconfigure) after every STOP of a transfer that touched it
  (addressed, a TX byte gone, or the last reload met a busy bus), not only
  when bytes were left: it costs 15–24 µs and a partial read is not always
  visible. The S3 raises transfer-complete for every STOP on the bus;
  ignore the others, so a reset never lands in front of the next aux's
  exchange. The ISR and the task run on different cores: share state under
  a spinlock, keep flash code (the spike's `Hist`) out of the ISR, free the
  interrupt before stopping the task. The first-byte start time was stale
  once per bus fault: check it lies in the request's bit time and fall back
  to the request end minus bit time.
- Phase 5: in 4 of about 60 stuck-SDA runs the S3 master read only zeros
  after its recovery (`i2c_master_bus_reset` resets only the FSM) until the
  run ended, while the slave was fine. Re-creating the bus after each reset
  didn't reproduce it either way in 24 runs, so the cure is unproven:
  `bus.i2c` re-creates its bus when every node replies badly after a
  recovery, counts it, and Phase 7 checks it on the bench.
- Phase 7: HELLO (46 fragments, ~48 mailbox exchanges) takes about 0.5 s on
  I2C at 100 Hz, with packing as before. Not measured in the spike (no
  session code); judge it at bring-up.
- 2026-12-03, review follow-up PR (no phase): the PR #150 review decisions,
  decided with the user one by one, are in design.md and the scopes of
  Phases 2–11 and Promote. Safety rules changed (asked first): `LinkLost`
  clears once disarmed; a watchdog trip latches every motor until a newer
  arm generation; paused actions are refused while armed on loops with a
  `link.aux` node; `timeout_ms` is capped at 1000 ms. Moved work: the core
  emergency-stop flag (Phase 3, set in Phase 8); the shared I2C port pool and
  the paused-action rule (Phase 5, with issue
  [#153](https://github.com/taruntom1/drivelink_v2/issues/153) to move the
  IMU onto `bus.i2c` later); two aux on one I2C bus (Phase 7 to Phase 9). The
  closed-loop type drops the feedback interface (an open point now). CI: a
  push to `aux_controller` runs every job, and `CiJob.inputs` covers the
  `linux-install` smoke scripts. The `.agents` skill is a stub, not a
  symlink. Phases 8, 9 and 11 can't defer their bench checks; Phase 10 can.
- Core version (user decision, 2026-12-03): the feature branch bumps the core
  version once, in Phase 10, to the next number at that time; Phase 11
  changes the same unreleased family without another bump.
- Phase 3 (2026-12-03) edited the Phase 5 scope (the aux types use
  `createPwmDir`/`createQuadrature`/`createServoPwm` with their own traits,
  `PwmDirHw`/`QuadratureHw`/`ServoHw` gain the aux fields, the aux encoder
  reports `SampleTiming::Measured` and `fresh` false on a lost cycle, the
  node calls `wantEndTick()`), the Phase 8 scope (`emergency_stop: true`,
  `cascade::Cascade::step` with `fresh` from the command counter) and the
  aux checks' inputs (the `cascade` and `velocity_estimator` libraries).
- Phase 5: `ServoOutput::setFallback` is called only from the servo's own
  loop, when the park value changes; the aux backend puts it in the next
  frame from that loop.
- Phase 3 steadied `host/test/motor_smoke.py`'s re-arm check: it asked for
  an exact 0.0 duty after re-arm in position mode and failed now and then
  (the 50 Hz mock plant can still cross an encoder count after the watchdog
  stop, so the hold drives a tiny duty). It now checks
  `waiting_for_command`, |duty| below the mock's 0.02 deadband and no
  applied duty. Superseded at the 2026-12-10 sync with `main`, which fixed
  the same flake differently: the check now resets the disarmed mock plant
  before ARM and asks for exactly zero duty.
- Phase 4b: the session drives `ChannelBank`: `feed()` for every valid
  command (configured or empty image), then `apply()` only for one with the
  configured layout and epoch; `poll()` on every exchange and from a timer
  (at least once per PWM period of the slowest motor, for reversals);
  `stop()` on the empty-image transition (it clears the latch); refuse
  CONFIGURE/START with REJECTED (wrong state) while `anyMotorReleased()`,
  and refuse a CONFIGURE that fails `configureNodeValid()` as malformed.
  The bank fills only encoder counts: 4b sets `sample_offset_us`.
- Phase 4a's gate ran without Docker: `ros-jazzy`, `ros-deb` and
  `ros-deb-install` were left to CI.
- Phase 5: the latch now clears when the aux drops its configuration, so
  the node needn't keep its arm generation across a DriveLink reboot.
- Phase 4a (2026-12-03) edited the Phase 6 scope (the IDF component for
  `aux_controller/common/`) and recorded the Phase 4b scope.
- Phase 5: link `aux_controller/test/support/` (`drivelink::aux_test_support`)
  from `firmware/test/native` to reuse `FakeBus`, `FakeHal` and `test_boards`,
  and add `aux_controller` to `native`'s inputs in `tools/validate.py`. On
  `START` (`Ok`), the aux keeps replying with `L_old` until DriveLink sends
  its first `cmd(L_new, new_epoch)`. DriveLink's side (aux-link.md, START):
  after START Ok one more `L_old` command without FLAGS bit 0, then the
  switch transfer at `L_new`, cyclic-only, whose reply it ignores (no lost
  cycle, no restart); it ignores `L_old` channel fields and `FAULT_MASK`
  from sending START until then. Use a new epoch for every CONFIGURE (the
  aux refuses the running or started one), and expect any `kNewSession`
  command to drop the aux's configuration. `ConformanceMaster` in
  `test_conformance.cpp` (`switchLayout`, `configureAndStart`) models this.
- Phases 6 and 9: SPI slave drivers should size each queued DMA transfer to at
  least `PreparedReply::rx_capacity` (always a multiple of 4) with TX
  zero-filled past `tx.size()` (LinkSlave's own storage already is, up to
  `rx_capacity`), so unexpected packed transfers and growing START layout
  switches never truncate RX; I2C slaves send filler past `tx.size()` rather
  than stretch SCL. Call `LinkSlave::poll(now)` from a timer (at least once
  per PWM period of the slowest motor) and reload TX when it returns `true`.
  Run `onTransfer`/`onCyclic`/`onMailbox` in task context (START and
  configuration drops open and close channels through `Hal`); `poll()` may
  run in an interrupt. Set `SlaveIdentity::max_command_bytes` /
  `max_state_bytes` to what the transport's buffers hold, and a
  `session_id` that changes every boot.
- Phase 5c: `bus.spi` may retire a finished transaction in `poll` (the node
  polls a `Pending` exchange again and starts no new one until it ends);
  `start` still refuses while one is pending. Phase 5a's review (2026-12-04)
  added the armed-implies-cyclic rule to design §6.3.
- Phase 5a (2026-12-04) edited the 5b scope (the attach API, vdev's
  `bus.sim`, `host-win`'s inputs) and the 5c scope (the NRST seam is built,
  the node's RAM above `kModuleRamBytes`, the I2C estimate, the records'
  tick cost), and design §4.1/§4.3.
- Phases 5b and 5c: the `link.aux` engine is about 4.7 KiB; a Core test
  with many nodes stays well inside the default limits. (5b made the native
  recording diag sink preallocate, so records from a real-time loop no
  longer allocate in tests.)
- Phase 5b (2026-12-04) edited the 5c scope (the aux types are registered
  and run on the node in 5c's bare-board checks) and design §4.2/§4.6.
- Phases 7 and 8: an aux motor's ROS joint, Tune and `cascade_pid` find it
  by item name like the local twin (checked in 5b: ROS `IntegrationAux`, the
  Tune test, `host-aux`). Phase 8's closed-loop type still copies flags,
  units and ranges (note above).
- Phase 7: at bring-up, check `link.aux`'s automatic timeout against the
  measured I2C exchange (the estimate's fixed cost is Phase 5c's) and the
  HELLO time on I2C at 100 Hz (about 0.5 s).
- Phase 6 (2026-12-05) edited the Phase 7 scope ("From Phase 6": the aux's
  pins and console, the `bus.i2c` clock that must match the I2C board, the
  spike runner at `edd374e`, the counters and stack marks to check).
- Phase 9: the F411 target can follow the S3 layout: a board type and board
  files as pure headers under `include/` and `boards/`, tested in
  `aux-native`, and SDK code under its own directory. The `Hal` allows
  allocation in opens and closes; the F411 needs none.
- Phases 10 and 11: the S3 aux keeps USB flashing (single-app table, no
  bootloader of ours), design §13's open point. An IDF build reads its app
  version at configure time, so a local build dir keeps an old `+g<sha>`
  until reconfigured; HELLO's check compares major and minor only.
