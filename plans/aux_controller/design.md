# Auxiliary controller — Design

Status: design agreed 2026-11-30, made transport-agnostic 2026-12-02 and
revised after the PR #150 and #152 reviews 2026-12-03; the link library
(Phase 1) is implemented. Decisions came from a brainstorm held first without the
code, then re-checked against the code and revised after an independent
review. The 2026-12-02 revision replaced the SPI-specific link with a
transport-agnostic one, built and tested on SPI and I2C together, and brought
closed-loop aux motors into the plan as the preferred motor path. Where the
code, the review or that revision changed a decision, the table says so.

---

## 1. Problem and goals

DriveLink runs out of peripherals and pins, not CPU. At 6 motors and 4
encoders it has used all six MCPWM operators and all four PCNT units. About
25 module pins are safe on the ESP32-S3 (the 29 that
`core/gpio_policy.hpp` allows modules, minus the strapping pins 0, 3, 45, 46),
and motors, encoders and the IMU's I2C already take about 22 of them.

An auxiliary controller ("aux") on the same PCB adds peripherals that
DriveLink commands over a board-level bus. Goals:

- **Transparent to the host.** The Pi agent, the ros2_control plugin, the GUI
  and the CLI see one bigger DriveLink. Aux hardware appears as ordinary module
  instances; no host code changes beyond what a wire change forces.
- **Transport-agnostic.** The link protocol, the channel model, the node and
  the aux module types never depend on the bus. A transport is a bus type on
  DriveLink and a transport driver on the aux. **SPI and I2C are built and
  tested together**; UART/RS485 and CAN (FD) can follow by adding a bus type
  and an aux driver only.
- **Multi-target.** The aux firmware runs on several MCUs: a second ESP32-S3 for
  bring-up, then STM32F411.
- **Safe on its own.** The aux reaches its safe states without DriveLink's help.

## 2. Decisions

| Topic | Decision | Note |
|---|---|---|
| Aux purpose | More encoder motors, servos and actuators; sensors and plain GPIO/ADC later | |
| Smartness | The protocol has two channel kinds: **raw I/O** (the loop closes on DriveLink) and **closed-loop motor** (the aux runs the cascade). **Closed loop is the preferred way to run aux motors.** Raw I/O is built first as the stepping stone; closed loop follows straight after the two-devkit HIL, before the F411. | Changed: was "hybrid per channel, PID on the aux"; closed loop moved from "later" into the plan 2026-12-02. Bandwidth in §5.8. |
| Closed-loop logic | The pure logic of `controller.cascade_pid` and the quadrature velocity estimator becomes **pure libraries** shared by DriveLink and the aux, extracted in the Phase 3 refactor | New 2026-12-02 |
| Closed-loop host type | One **`controller.aux_cascade_pid`** per motor, with the **same item names as `controller.cascade_pid`**, `realtime: any` (SPI or I2C) | New 2026-12-02 |
| Closed-loop data | **Mode, active setpoint and a command counter in every cyclic frame**; gains and limits as acknowledged **mailbox** messages; signals at the bus rate, with a **`telemetry` level** (basic or full) | New 2026-12-02 |
| Closed-loop rate | The aux runs the cascade from **its own timer** at `control_hz` (default 1 kHz), independent of the bus | New 2026-12-02 |
| Transports | **SPI and I2C** from the start, both tested during implementation; UART/RS485 and CAN later | Changed 2026-12-02: was "SPI first" |
| Cycle model | A **polled exchange**: each cycle DriveLink sends one command image and receives one state image. The aux prepares its reply before the exchange starts, so the state reflects commands up to the **previous** exchange, on every bus. | Changed 2026-12-02 |
| Host model | A transport-agnostic **`link.aux` node** per aux, referencing a shared **bus instance** (`bus.spi`, `bus.i2c`); **aux module types** reference the node | Changed 2026-12-02: was one node type per transport |
| Real-time placement | Set by the bus type: `bus.spi` `realtime: required`, `bus.i2c` `realtime: forbidden` (like the IMU). The node is `any`; raw-I/O motor and encoder types stay `required`, so they fit only on real-time buses. | New 2026-12-02 |
| Exchange driving | The **node** drives it through an async bus API (`start` / `poll`), from the loop tick and a new **core end-of-tick hook** | Refined 2026-12-02 |
| Logic reuse | The pure logic of `pwm_dir`, `quadrature` and `servo_pwm` is **parameterised** (item ids, diag codes, backend factory); local and aux types are two instantiations | From the review |
| Frame | **One link frame format on every bus**: header, payload, CRC-16. Lengths are fixed per session for each exchange kind and direction. A bus adds only its own wrapping (SPI padding, UART delimiters, CAN splitting). | Changed 2026-12-02 |
| Mailbox | **Separate mailbox exchanges** (their own frames), announced one tick ahead in the cyclic command; at most one per tick per node. On SPI and I2C the mailbox frames ride in the announced tick's cyclic transfer, after the cyclic frames | Changed 2026-12-02: was a slot in every SPI frame; packed into the cyclic transfer in Phase 2 (2026-12-03), as the S3 SPI slave can't re-arm between back-to-back transfers above 26.67 MHz |
| Timestamps | The aux reports each sample's time **relative to the start of the previous cyclic exchange**, as each aux transport driver reports it (SPI NSS edge; on I2C the first request byte, §5.6). DriveLink converts to its own clock. No clock sync. | Refined 2026-12-02: was the CS edge; the reference exchange defined 2026-12-03; the I2C event chosen in Phase 2 (2026-12-03) |
| Lost samples | The encoder seam reports **"no new sample"**; the estimator skips it and takes dt from its caller (the aux backend the measured time between samples, the local backend the nominal period as today). Only the link rule disarms. | From the review; dt from the caller 2026-12-03 |
| Aux count | **Several per bus**: `node_id` is unique on its bus and the bus maps it (I2C address, SPI CS slot) | Refined 2026-12-02 |
| Aux identity | A **build-time board file** per aux board (transport, pins, pin table, node id), plus optional **address straps** added to the node id | New 2026-12-02 |
| Bus budget | Each bus estimates its exchange time; a latched `BusOverloaded` blocks ARM above **50 % of what the loop period leaves after the loop's run time** | New 2026-12-02; against the run time 2026-12-03 |
| Shared-bus faults | **Software recovery**: bounded timeouts, I2C bus recovery, `BusFault`; each aux still falls back on its own watchdog | New 2026-12-02 |
| HW enable | The aux drives its own **driver enable**; a board-level **e-stop chain** cuts it in hardware | |
| Config ownership | **Aux describes, DriveLink configures.** The aux stores no channel config. | Kept |
| Aux pins | **DriveLink picks aux pins** (params of the aux types); the aux validates them against its own pin table | |
| Safe states | The **twins' existing behaviour**: motors force PWM low; servos follow `disarm_mode`. Servo channels carry **output + fallback pulse every frame**. All outputs off before configuration. | Refined after reading `mod_servo` |
| Emergency stop | A **generated per-type flag** puts a type on the core's emergency-stop list (actuators implicitly), so `controller.aux_cascade_pid` gets `emergencyStop()` too | New 2026-12-03, from the PR #150 review |
| Paused actions | While armed, the core refuses a paused action on **any loop that hosts a `link.aux` node** | New safety rule 2026-12-03, from the PR #150 review |
| Motor reversal | **The aux enforces it**: zero, at least one PWM period, then DIR | New safety rule, from the review |
| Aux watchdog | `timeout_ms`, **default 0 = automatic**: 3 loop periods + 5 ms + the bus's exchange time, **at most 1000 ms**. An explicit value below that floor, or a floor above the cap, blocks ARM. A trip **latches** every motor off until a newer arm generation. | Changed 2026-12-02: was default 20 ms; cap and latch 2026-12-03 |
| Link loss | Two codes: **`LinkDown`** (`blocks_arm`, whenever not cyclic) and **`LinkLost`** (`disarms`, raised only while armed, cleared once disarmed) | New safety rule; split after the review; clearing changed 2026-12-03 |
| Aux absent or refusing | Instances always run; **latched `blocks_arm` codes** clear by themselves | Differs from local hardware types on purpose |
| Aux reset, disarmed | **Position stays continuous** through a per-channel count offset | From the review |
| Aux updates | **Our own aux bootloader** speaks the aux link on the board's transport for normal updates. The **STM32 ROM bootloader stays as recovery**, driven by DriveLink over every bus type it supports. A new aux-update core family. | Changed 2026-12-02: was ROM bootloader only. Wire change: the next core version, bumped once for the feature branch (2026-12-03). |
| Reset and boot lines | **NRST per aux** (a `link.aux` param, open-drain), **one BOOT0 per bus** (a bus param). A ROM recovery holds every other aux on that bus in reset. | Changed 2026-12-02: was NRST + BOOT0 per aux |
| I2C bus | `bus.i2c` is a **general I2C bus**; only aux nodes use it in this work, and the IMU moves onto it in a later change ([#153](https://github.com/taruntom1/drivelink_v2/issues/153)). Both claim I2C ports from **one shared pool**. Designed for **400 kHz**. | New 2026-12-02; shared pool 2026-12-03 |
| Repo | This repo: link protocol in `protocol/`, aux firmware in `aux_controller/`, one `VERSION` | |
| Firmware stack | Vendor SDK + thin own HAL (ESP-IDF on the S3, STM32 LL/HAL on the F411); transports and channels behind our own C++ interfaces | Kept |
| First channel types | Aux PWM/DIR motor, aux quadrature encoder, aux servo; then the closed-loop motor | GPIO and ADC later |
| Pin budget | The two **open-loop motors move to an SPI aux**, freeing 4 DriveLink pins | §4.7 |
| Tests | A native **transport conformance suite** over fake buses; simulated aux in vdev; two-devkit HIL on **SPI and I2C**; F411 HIL later, with two aux on one I2C bus | Refined 2026-12-02 |

## 3. Overview

```mermaid
flowchart LR
    Host["Pi agent / ROS / GUI"]
    subgraph DL["DriveLink (ESP32-S3)"]
        Core["Core: layout, loops, safety"]
        Ctl["controller.cascade_pid"]
        AuxTypes["aux module types<br/>(aux PWM/DIR, aux quadrature, aux servo)"]
        Node["link.aux node<br/>(link protocol, session)"]
        Bus["bus instance<br/>(bus.spi / bus.i2c)"]
    end
    subgraph AUX["Aux (ESP32-S3 / STM32F411)"]
        Tr["transport driver<br/>(SPI slave / I2C slave)"]
        Link["link protocol<br/>(cyclic + mailbox exchanges)"]
        Ch["channel drivers"]
        HAL["target HAL"]
        Boot["aux bootloader"]
    end
    Host <-->|"serial (unchanged)"| Core
    Ctl --> AuxTypes
    AuxTypes <--> Node
    Node <--> Bus
    Bus <-->|"SPI or I2C, NRST, BOOT0"| Tr
    Tr --> Link --> Ch --> HAL
    Boot -.-> Tr
```

The host only ever sees DriveLink's types, instances and items. A
`controller.cascade_pid` wired to an aux actuator and an aux feedback works as
it does with local hardware, including tuning, capture, test generation and
ROS joints.

## 4. DriveLink side

### 4.1 Node and bus types

Three new instance types, and a simulated bus for native builds (Phase 5a:
`link.aux` 0x48, `bus.spi` 0x40, `bus.i2c` 0x41, `bus.sim` 0x42; the bus API
and `bus.sim` are in `mod_bus`, the node in `mod_aux_link`).

**`bus.sim`** (native builds only: tests and vdev) hosts a simulated aux,
aux_common's `LinkSlave` on a built-in ESP32-S3-like board, for each node that
attaches; `transport`, a live `present_mask` and a deterministic
`loss_permille` ([mod_bus README](../../firmware/components/mod_bus/README.md)).

**`link.aux`** — one instance per aux board, transport-agnostic.
`realtime: any`; it takes the loop of its bus (refs must share a loop,
`layout_validation.cpp`), and every aux instance that references it runs in the
same loop.

- **Params:** a required `bus` ref; `node_id` (unique on its bus, §5.7);
  `nrst` (GPIO-flagged, DriveLink's pin policy, `reboot_required`, driven
  open-drain); `timeout_ms` (the aux watchdog, default 0 = automatic, max
  1000, `locked_while_armed`, §6.1).
- **Signals:** link state (enum: down, hello, configuring, cyclic, held in
  reset, updating), good and lost cycle counts, the age of the last good
  reply, the effective watchdog timeout, the aux's link version, its build id
  (u32 words), its MCU kind and transport, its reset count as seen by
  DriveLink, whether it runs its app or its bootloader, and the last config
  refusal reason.
- **Diag codes** (latched codes carry no args, so reasons go into records or
  signals):

| Code | Kind | Flags | Meaning |
|---|---|---|---|
| `InitFailed` (1) | record | | the node's own start failed (NRST pin, bus not usable) |
| `LinkDown` | latched | `blocks_arm` | the link is not cyclic: no aux, HELLO not done, config not accepted, too many lost cycles, node id mismatch, held in reset for another aux's recovery |
| `LinkLost` | latched | `disarms` | raised **only while armed**: lost cycles past the effective timeout, an aux reset, or a reply flag (watchdog tripped, unconfigured, epoch mismatch). Clears once DriveLink has disarmed, so ACK_FAULT can clear the Fault; `LinkDown` keeps ARM blocked while the link is not cyclic. |
| `VersionMismatch` | latched | `blocks_arm` | the aux speaks another link version or runs another firmware `VERSION` |
| `TimeoutTooShort` | latched | `blocks_arm` | an explicit `timeout_ms` is below the floor, or the floor is above the 1000 ms cap (§6.1) |
| `AuxReset` | record | | the aux's session id changed; args: old and new reset count |
| `ConfigRejectReason` | record | | the aux refused a channel; args: instance and reason |
| frame CRC, sequence, node id and timing errors | counters | | |

A `disarms` code latches Fault on every raise, even while disarmed
(`docs/protocol/diag.md`), and a code's flags are fixed. That's why the two
link conditions are separate codes, and why `LinkLost` is raised only while
armed (the node learns the arm state from `onArmTransition`).

**`bus.spi`** — one SPI master. `realtime: required`.

- **Params:** `sclk`, `mosi`, `miso`, `cs0`…`cs3` (GPIO-flagged; unused CS
  slots left unset), optional `boot0` (GPIO, §6.2), `spi_mode`, `clock_hz`
  (default mode 0 and 10 MHz, raised after measuring), all
  `reboot_required`.
- A node's `node_id` is the index of its CS slot.

**`bus.i2c`** — one I2C master, a general bus. `realtime: forbidden` (blocking
transfers, as `imu.bno055` already does; see `mod_imu_bno055/README.md`).

- **Params:** `port`, `sda`, `scl`, optional `boot0`, `clock_hz` (default
  400 kHz), the transfer timeout, all `reboot_required` except the timeout.
- A node's `node_id` is its 7-bit address (0x08–0x77, never the ROM
  bootloader's address, §8).
- General: its interface is address + write/read. Only aux nodes use it in
  this work. `imu.bno055` keeps its own port until a later change moves it
  onto `bus.i2c` ([#153](https://github.com/taruntom1/drivelink_v2/issues/153));
  until then, the IMU takes one of the S3's two ports and the aux bus the
  other. Today the IMU claims its port from a pool of its own
  (`bus_idf.cpp`), so nothing at layout time stops `bus.i2c` taking the same
  port. Phase 5 moves the claim into **one pool shared by `imu.bno055` and
  `bus.i2c`**: a port claimed twice fails `start()` with `InitFailed`, whose
  record names the owner.

**Bus diag codes** (both types):

| Code | Kind | Flags | Meaning |
|---|---|---|---|
| `InitFailed` (1) | record | | the bus driver or its pins failed to start |
| `BusOverloaded` | latched | `blocks_arm` | the estimated exchange time of all its nodes is over 50 % of the period remaining after module ticks (§4.8) |
| `BusFault` | latched | `blocks_arm` | the bus is unusable (I2C: SDA or SCL held low after recovery; SPI: driver error) |
| `BusRecovered` | record | | an I2C bus recovery ran; args: the line that was stuck |
| aborted transfers, explicit timeouts, recoveries, driver errors | counters | | ESP-IDF's synchronous I2C API groups NACK, timeout and arbitration loss in its aborted status. |

### 4.2 Aux module types and the refactor

| Aux type | Local twin | Shared logic | `realtime` |
|---|---|---|---|
| `actuator.aux_pwm_dir` | `actuator.pwm_dir` | `mod_motor` PWM/DIR logic | `required` |
| `feedback.aux_quadrature` | `feedback.quadrature` | `mod_motor` quadrature logic and velocity estimator | `required` |
| `actuator.aux_servo_pwm` | `actuator.servo_pwm` | `mod_servo` servo logic | `any` |
| `controller.aux_cascade_pid` | `controller.cascade_pid` (+ its actuator and feedback) | the cascade and estimator libraries, run **on the aux** (§9) | `any` |

- **Real-time placement follows the twins.** The motor and encoder types are
  `required`, so the layout check accepts them only on a node whose bus is
  real-time (today `bus.spi`). Servos, and later GPIO and ADC, work on any bus.
  No new rule is needed: the existing ref and real-time checks enforce it.
- **Refactor (Phase 3).** Today `PwmDir`, `Quadrature` and `ServoPwm` sit in
  anonymous namespaces and hard-code their generated item ids, `kDesc`, diag
  source and the link-time `hw::open…` factory. Each becomes a class taking a
  small traits struct (item ids, diag codes, backend factory), and the local
  and aux types are two instantiations. Native tests run both.
- **Shared libraries for closed loop (Phase 3).** The pure logic of
  `controller.cascade_pid` (`mod_motor/src/controller.cpp`: mode switch with
  bumpless transfer, holds until a fresh command, limits, the two
  `pid::Kernel`s) and the quadrature velocity estimator move into pure C++20
  libraries beside `pid` (`firmware/components/cascade` and
  `firmware/components/velocity_estimator`), with no behaviour change. The
  cascade takes "a fresh command" from its caller (DriveLink: input
  receipts; the aux: the command counter). `controller.cascade_pid`
  becomes a thin wrapper of core bindings around them, and the aux builds the
  same libraries (§9). Native tests run them once and both sides inherit them.
- Each aux type has its **own type id and diag source** (sources resolve from
  the type), and the **same items as its twin**, except that the pin params
  become aux pin params (u8, not GPIO-flagged, encoded as the aux reports them
  in HELLO, §5.5), plus a required `node` ref.
- `actuator.aux_pwm_dir` and `feedback.aux_quadrature` implement the same C++
  interfaces (`kActuatorInterface`, `kFeedbackInterface`), so
  `controller.cascade_pid` wires to them unchanged, and ROS joints and the
  Tune page find the same names. `actuator.aux_servo_pwm`, like its twin, has
  no actuator interface.
- **Aux backend.** `write` and `writeDuty` store into the channel's slot in the
  node's command image; `forceLow` and `stop` set its force state. The slots
  are **atomic**, because the monitor calls `forceLow`, `stop` and `writeDuty`
  (`servo_pwm.cpp:418`) concurrently with the loop. `read` takes the count from
  the latest reply. Channel fault bits in the reply surface as backend `write`
  or `read` errors, so the shared logic raises its own `DriverFault` or
  `ReadFailed` as it does locally.
- The servo's output and fallback are set apart, each one CAS on the slot, so
  the monitor stopping the output and the loop moving the fallback never undo
  each other (Phase 5b). The core destroys instances in layout order, so the
  node goes before its aux instances: a backend checks the node's lifetime
  flag before touching it (the servo logic stops its output from its
  destructor).
- So almost **no params cross the link**: the duty cap, invert, the zero tick
  on reversal, servo angle-to-pulse mapping, `trim` and slew limiting all stay
  in the shared logic on DriveLink. Only the hardware setup crosses at
  CONFIGURE (pins, `pwm_freq_hz`, `glitch_ns`, pull-ups, all already
  `reboot_required`), and servo safe outputs travel in every frame (§4.4).

**Seam changes**

| Seam | Change | Local backend |
|---|---|---|
| `QuadratureCounter::read` | returns the count, the sample time, and whether it is a new sample | always new, sampled at tick start; behaves exactly as today |
| Velocity estimator | on "no new sample" it keeps its estimate and adds the tick's dt to the next interval; it takes dt from its caller (the aux backend passes the measured time between samples) | passes the nominal period × elapsed ticks, as today: unchanged results |
| `ServoOutput` | gains `setFallback(ticks)`, called by the shared logic from the owning loop whenever its park snapshot changes (Phase 3: loop only, so a monitor fault reaches it at the next tick, before the next frame) | no-op |
| All three | gain `poll()`, called by the shared logic once per tick from the loop before its write or read (Phase 5b): the aux backends raise and clear `ConfigRejected` there | no-op |
| `QuadratureSample` | gains `restart`: the counter restarted (an aux reset or a new configuration, §4.6), so the logic re-primes on the sample: its new base, velocity 0 (Phase 5b) | never set |

The servo seam keeps its 14-bit ticks; the aux backend converts them to
microseconds for the wire, and the aux converts microseconds to its own timer.

### 4.3 Tick timing, the core hook and the bus API

The core gets an **end-of-tick hook** for instances: a new optional `Instance`
method called after every module of the loop has ticked and before
`m_groups->endTick` (`loop.cpp`). Within one tick of the node's loop:

1. **Tick start, node:** `poll` the bus for the replies of the exchanges it
   started last tick. A reply that is not finished, fails its CRC or carries
   another node id is a **lost cycle**: every aux feedback reports "no new
   sample" this tick.
2. **Module ticks:** aux feedback reads, the controller runs, aux actuators
   write their slots.
3. **End-of-tick hook, node:** `start` the next cyclic exchange, carrying this
   tick's commands, and a mailbox exchange after it when one is due (§5.4).

The **bus API** is the same for every bus type (`mod_bus/bus.hpp`, Phase 5a):
`start(node_id, tx, rx_len)` and `poll(node_id)`, plus the time the bus
started each exchange, its exchange-time estimate (§4.8) and its framing (SPI
or I2C, which fixes the transfer geometry). A node attaches its node id at
start. Each bus implements it its own way:

- **`bus.spi`** (real-time loop): `start` queues the transaction with zero
  timeout and `poll` fetches it with zero timeout, so neither blocks.
- **`bus.i2c`** (non-real-time loop): `start` runs a bounded blocking
  write-then-read transfer, so the result is ready at the next tick's `poll`.
  The transfer timeout bounds it, and the loop-stall monitor still covers a
  pathological bus, as for the IMU.

Commands reach the aux about one transfer time after the tick; feedback is
about one tick older than local feedback.

The hook is a core API change: native tests, the core README, and the
real-time rules (bounded, no allocation, no blocking in real-time loops).

**ESP-IDF SPI master in the loop** ([spi_master, IDF v5.5.2](https://docs.espressif.com/projects/esp-idf/en/v5.5.2/esp32s3/api-reference/peripherals/spi_master.html)):
queuing and fetching with zero ticks are nonblocking queue operations. Buffers
are allocated at start, DMA-capable internal RAM, 4-byte aligned, lengths a
multiple of 4; set `SPI_TRANS_DMA_BUFFER_ALIGN_MANUAL` so a bad buffer is an
error rather than a hidden reallocation. Enable `CONFIG_SPI_MASTER_ISR_IN_IRAM`
so transfers continue while flash writes stall the cores. An interrupt
transaction costs about 26 µs of overhead. The device is used only from the
loop task in normal operation; aux updates hand it over while disarmed (§8).

**ESP-IDF I2C master** (`i2c_master`, as `mod_imu_bno055` uses it): one
`i2c_master_transmit_receive` per exchange (write, repeated start, read), with
the same bounded-timeout rule as the IMU.

**When frames stop.** A paused action returns before module ticks
(`loop.cpp`), and `Core::stop()` calls `emergencyStop()` after the loops are
disabled (`core.cpp`). In both cases no exchange is started, and the aux falls
back on its own watchdog. A paused loop is not an aux reset: the node keeps the
session and resumes (the reply waiting from before the pause is accepted;
the aux's tripped watchdog clears at the next arm generation).

**Paused actions while armed (new safety rule).** Today the core refuses a
paused action while armed only on a real-time loop. An I2C aux node runs on a
non-real-time loop, often the IMU's, whose calibration and mode actions pause
it; armed, that would trip every aux on the loop and `LinkLost` would disarm
the device. So while armed the core refuses a paused action on **any loop
that hosts a `link.aux` node** (Phase 5). Disarmed, the pause runs and the
node resumes as above. Built in Phase 5a as an opt-in: an instance
calls `InstanceContext::refusePauseWhileArmed()` at start, and the core
refuses paused actions on its loop while armed, as on a real-time loop.

### 4.4 Arming, emergency stop and servo outputs

- **Motors:** every command frame carries the arm generation and a **force bit
  per motor channel**. The bit is set while the DriveLink instance is forced
  (from creation until `onArmTransition(true)`, after DISARM, after
  `emergencyStop()`), so the aux mirrors each actuator's own gate.
- **Servos:** they output while disarmed in `hold_park`, so an enable bit can't
  mean "outputs allowed". Each servo channel carries two u16 fields in
  microseconds every cycle:
  - **output**: what the shared logic last wrote (0 = stop pulses), including
    the park pulse while disarmed;
  - **fallback**: the park pulse when `hold_park` is active, the config is
    valid and there is no fault; otherwise 0. It follows `trim` changes while
    armed.
  The aux applies **output** while frames arrive and **fallback** when its
  watchdog trips, so `hold_park` still holds on a hung DriveLink, as the user
  guide promises.
- `emergencyStop()` on the monitor task writes the atomic slots; the next frame
  carries them. If DriveLink's loop has stalled, no frame comes, and the aux
  watchdog applies the fallback (servos) or forces PWM low (motors).
- **The emergency list.** The core calls `emergencyStop()` only on the
  instances on its emergency list. A **generated per-type flag** in
  `protocol/defs` adds any type to the list (actuators stay on it
  implicitly): `emergency_stop: true` in the type's YAML, built in Phase 3
  (`TypeDesc::emergency_stop`; not in the descriptor hash where unset).
  `controller.aux_cascade_pid` sets the flag (Phase 8), so the watchdog,
  stall and Shutdown paths set its force bit at once, not on its loop's next
  tick. The flag is DriveLink-internal and not on the wire.

### 4.5 Absent, late or refusing aux

The bus, node and aux instances **always start**; aux and bus hardware errors
never fail `start()` (except a bus whose own driver or pins fail, `InitFailed`).
Instead:

- No link, a refused config, too many lost cycles or a node id mismatch:
  `LinkDown` (`blocks_arm`). A different link version or firmware `VERSION`:
  `VersionMismatch`. An overloaded or stuck bus: `BusOverloaded` or `BusFault`
  on the bus.
- The aux refuses a channel's config (pin conflict, a pin without the needed
  peripheral, a frequency its timer can't share): a latched `ConfigRejected`
  (`blocks_arm`) on that instance, plus a `ConfigRejectReason` record with the
  numeric reason.
- All of them clear by themselves when the aux comes up and accepts. An aux
  that boots late or resets while disarmed is reconfigured automatically; it
  never needs a DriveLink reboot.

### 4.6 Encoder continuity across an aux reset

An aux reset restarts its counts at 0. While armed it disarms anyway
(`LinkLost`). While disarmed, `feedback.aux_quadrature` keeps a per-channel
offset: it takes the first count after the reset as continuing from the last
known count and re-primes the estimator. The aux does not promise a count
survives a reopened channel either, so a new configuration (a new epoch) is
treated the same way (Phase 5b: the backend's offset and
`QuadratureSample::restart`). Motion during the reset itself is
lost; the `AuxReset` record and the node's reset count make that visible.

### 4.7 Pin budget

| Bus | DriveLink pins |
|---|---|
| SPI | SCLK, MOSI, MISO, one CS per aux, one NRST per aux, one BOOT0: **4 + 2N** |
| I2C | SDA, SCL, one NRST per aux, one BOOT0: **3 + N** |

One SPI aux costs 6 pins, as before. The two **open-loop motors move to an SPI
aux** (`actuator.aux_pwm_dir` needs a real-time bus; no encoder, so the extra
tick of latency costs nothing), freeing 4 pins; with the ~3 already free that
covers the SPI link. If our PCB also avoids GPIO 38/48 (an RGB LED on some
devkits, `docs/bench.md`), only 5 are free and one more must be found. An I2C
aux bus as well needs 4 more pins for its first aux (§13). DriveLink keeps its
four encoder motors local.

### 4.8 Bus budget

Each bus type estimates one exchange's time from its clock, the frame lengths
and its fixed overhead (SPI driver cost; I2C address bytes, start, repeated
start and stop). The bus sums, for every node on it, one cyclic exchange plus
one mailbox exchange, and raises `BusOverloaded` (`blocks_arm`) while that sum
is over **50 % of what the loop period leaves after the loop's run time**:
exchanges start at the end-of-tick hook, after the module ticks, and on I2C
they block inside the tick next to the IMU's blocking reads, so a sum that
fits the bare period can still lose every cycle or overrun the loop. The run
time is the loop's measured module run time, without the bus's own
exchanges; on I2C the exchange time also counts as the loop's run time for
its overrun and stall checks. The bus rechecks on every tick, including
while armed, and reflects changes to the configured geometry and loop rate.
The rate is `locked_while_armed`. An over-budget tick raises the condition
immediately. One second of consecutive in-budget ticks clears it. The
threshold remains 50 % and the diagnostic blocks ARM.

## 5. Aux link protocol

### 5.1 Layers

| Layer | Owns | Lives in |
|---|---|---|
| Transport | Moving one exchange; its wrapping (SPI padding, UART delimiters, CAN splitting); reporting when each exchange started; bus-level error handling | DriveLink bus types; `aux_controller/common/` transport interface, drivers in `aux_controller/targets/*` |
| Link protocol | The frame, the two exchange kinds, the cyclic image, the mailbox fragment stream, the session (HELLO, CONFIGURE, START) and the watchdog semantics | `protocol/` (pure C++20, both ends) |
| Channel model | Channel classes, their config records and their cyclic fields | `protocol/` (shared definitions) |

The link protocol has its **own version byte** (aux link v2), independent of
core, time and diag, as those are of each other. Peers with different versions
refuse each other: no backward compatibility, as everywhere in the repo. The
firmware `VERSION` is compared too (§4.5).

### 5.2 Frames and exchanges

- **Frame:** the same bytes on every bus: link version, exchange kind, node id,
  sequence (u8), payload, CRC-16/CCITT-FALSE (`protocol/crc.hpp`) over the
  whole frame. The CRC stays even where the bus has its own (CAN).
- **Exchange:** DriveLink sends a request frame and receives a reply frame.
  The aux prepares each reply **before** the exchange starts, so a reply never
  depends on the request it travels with: it carries the sequence of the
  **previous** request and state up to it. That holds on every bus (on SPI
  because the transfer is full-duplex; on I2C because the read follows the
  write at once).
- **Lengths** are fixed per session for each exchange kind and direction, so
  SPI and I2C masters always know how much to clock. Cyclic lengths follow the
  configured channel list (CONFIGURE); the mailbox frame length (32 bytes) is
  a constant of the link version, so HELLO can travel before any
  configuration. The byte layouts are in
  [docs/protocol/aux-link.md](../../docs/protocol/aux-link.md).
- **Node id** in both directions; a receiver refuses another node's frame
  (checked after the CRC).
- **Two exchange kinds:**
  - **Cyclic**, every tick (§5.3 for its image).
  - **Mailbox**, only when needed (§5.4).

### 5.3 Cyclic image

- **Command (DriveLink → aux):** header, arm generation, flags ("a mailbox
  exchange follows after the next cyclic exchange", §5.4; "new session",
  §5.5), motor force bits (a force bit on a non-motor channel is
  malformed), config epoch, then one
  fixed field set per configured channel (motor: duty as i16; servo: output
  and fallback as u16 µs; closed-loop motor: mode, active setpoint, command
  counter, §9.3).
- **State (aux → DriveLink):** header (with the previous command's sequence),
  aux session id (changes on every aux boot), config epoch, status flags
  (watchdog tripped, latched until a newer arm generation; unconfigured;
  mailbox pending; per-channel fault bits),
  then one field set per channel (encoder: count as i32 and its sample time,
  §5.6; closed-loop motor: its basic or full signals, §9.3).
- The **layout** of both images follows the configured channel list, which
  DriveLink sends in CONFIGURE. Both sides check the config epoch in every
  frame, so a frame built for an old layout is never applied. At most 16
  channels per aux; force and fault bits are u16 masks.
- **The empty image.** Until START, and whenever a side has no
  configuration, the image has no channels and epoch 0. Each side decodes
  with its own layout and, failing that, as the empty image. Acting on one is
  a **one-time transition**, since both sides exchange empty images all
  through HELLO, CONFIGURE and START: the aux drops its config (outputs off,
  empty replies) only on an empty command once a configured layout has run,
  or on a "new session" command while it holds a started configuration
  (DriveLink rebooted, Phase 4b review); DriveLink restarts
  the session only from its running state, on a new session id or on an
  empty or unconfigured reply after at least one good reply with the new
  epoch.

### 5.4 Mailbox exchanges

The protocol defines mailbox messages (request/response, with a message id)
and splits them into **fragments** with a small header (message id, offset or
index, last-fragment flag). Fragments travel only in **mailbox exchanges**:

- The aux sets "mailbox pending" in its cyclic state when it has a fragment to
  send; DriveLink has its own queue.
- **One tick ahead** (decided in the Phase 1 review): when either side has
  something, the node sets "a mailbox exchange follows" in cyclic command n,
  and the mailbox exchange runs with cyclic exchange n+1, at most one per
  tick per node. The aux keeps both next replies ready; the mailbox reply
  for tick n+1 is rebuilt after tick n's mailbox exchange, so its ack is one
  exchange behind and no more.
- **Packed on SPI and I2C** (Phase 2): the mailbox exchange travels in the
  same bus transfer as cyclic exchange n+1, its frames right after the
  cyclic ones (the request after the command, the reply after the state;
  on SPI both start at the same offset, the longer cyclic frame rounded up
  to 4 bytes). The aux knows from command n that
  the next transfer is the longer one and preloads both replies together.
  A separate transfer right behind the cyclic one failed on the S3 SPI
  slave, which needs 18 µs after CS rises to load its next reply while
  IDF's master leaves about 21 µs: 1.6–5.4 % of mailbox exchanges failed
  (cut short, or the previous reply again) at 40–60 MHz. Packed, every
  clock up to 60 MHz was clean, with one queue and fetch per tick; on I2C
  packing saves an address phase and the slave's reset between transfers. Later transports (UART, CAN) may send the
  mailbox frames as their own message.
- An idle mailbox costs nothing on any bus.
- A mailbox exchange is a request/reply pair like the cyclic one, so the same
  loss and retry rules apply; a lost fragment is resent.
- **A window of two** per direction (Phase 1 review; Phase 1 first had
  stop-and-wait): a u8 fragment sequence and a cumulative ack of the peer's
  last fragment accepted in order. The ack arrives one mailbox exchange late,
  so two fragments in flight move one fragment per mailbox exchange without
  loss: 21 data bytes each, messages up to 1024 bytes. A sender goes back to
  its oldest unacked fragment when its ack is overdue, waiting a little
  longer after each go-back without progress; a receiver drops duplicates
  and acks them again, ignores fragments past a gap, and drops a partial
  message on an index out of order.
- **Requests and responses only:** DriveLink sends every request, HELLO
  included, one at a time, and the aux answers each with one response; the
  aux never pushes. A known request with a body it refuses gets REJECTED
  (malformed, wrong state), an unknown one UNSUPPORTED. A request fails
  after 16 mailbox exchanges without progress and is sent at most 3 times;
  then `LinkDown` and a session restart.
- CAN later maps the two kinds to message ids, the mailbox below the cyclic
  ids in priority.

### 5.5 Session

0. **New session**: from boot, DriveLink sets the "new session" flag in
   every command, and the aux resets its mailbox streams on each one.
   DriveLink clears the flag once a reply's sequence echoes a flagged
   command, then starts the mailbox. This keeps a DriveLink that reboots
   mid-session from having its first fragments taken as duplicates.
1. **HELLO** (requested by DriveLink at the start of each session): link
   version, firmware `VERSION`
   and build id, MCU kind and unique id, transport, whether it runs its app or
   its bootloader (§8), maximum cyclic frame lengths, and the **pin table**:
   each pin's encoding (an STM32 pin as `port << 4 | pin`, an ESP32 pin as its
   GPIO number), the channel classes it can serve with the peripheral instance
   (for example "encoder A on TIM2"), and whether its reset state is unsafe for
   an output (§6.2).
2. **CONFIGURE** (DriveLink → aux): the node settings (the effective watchdog
   timeout), then one record per channel: class, pins and hardware params. The
   aux validates **every** record (pin exists, serves the class, no conflict,
   peripheral free, frequency compatible with the timer's other channels)
   before it changes anything, and answers per channel.
3. **START** (DriveLink → aux): the aux opens the new channels with every
   output off (a motor needs a clear force bit and, after a watchdog trip, a
   newer arm generation; a servo a nonzero output pulse). Because
   `StartResponse` travels packed in the next transfer while DriveLink still
   clocks the previous layout (`L_old`), the aux keeps replying with `L_old`
   until the first valid command with the new layout and epoch arrives,
   accepting either layout on RX (with SPI RX capacity covering
   `max(L_old, L_new) + 32`), and answers a retried `START` for that pending
   epoch with Ok (Phase 4b, no wire change). DriveLink, on START Ok, sends
   one more old-layout command without "mailbox follows", then switches with
   a cyclic-only transfer whose reply (still the old layout) it ignores, so
   no mailbox frame is lost at a START; until then it ignores the old
   layout's channel fields and fault bits. CONFIGURE refuses an epoch that is
   running or started (REJECTED, wrong state): the epoch alone tells the two
   layouts' frames apart (Phase 4b review, user decisions 2026-12-03).

An aux reset (a new session id) while disarmed restarts the session
automatically. Aux-side error counters run over the same mailbox (COUNTERS),
and an unknown request gets UNSUPPORTED.

### 5.6 Sampling and timestamps

The aux can't know when the exchange its reply rides in will start: the reply
is prepared before the exchange, and DriveLink's end-of-tick hook moves with
module run time. So the aux's **transport driver reports when each exchange
started**:

| Transport | Exchange-start event on the aux |
|---|---|
| SPI | NSS falling edge (EXTI or a timer capture on NSS) |
| I2C | the first request byte arriving (an RX interrupt at one byte) minus two byte times; falls back to the request's end minus its bit time |
| UART (later) | start of the request frame |
| CAN (later) | the request's RX timestamp |

On I2C (Phase 2): the IDF slave driver (v2) has no address-match event; its
receive callback comes at the repeated start, the request's bit time plus
21–31 µs after the START, and the real SCL period with weak pull-ups is
longer than nominal (6 % at 400 kHz), so "request end minus bit time" was
11–25 µs late for 21–29-byte requests and 71 µs for 61 bytes. The first
request byte (the RX FIFO watermark at one byte, then raised) minus two
byte times was within −5…+1 µs of the START edge at 100–400 kHz. A GPIO interrupt on the
START is exact for a lone aux but on a shared bus marks the first exchange
of the tick, another aux's (1.1–2.7 ms early for the second address), so no
I2C aux uses it. The first-byte time is checked against the request's end
(it must lie within the request's bit time, ±25 %); outside it, after a bus
fault left a stale first byte, the aux uses the fallback.

DriveLink's side: `bus.spi` records each exchange's CS falling edge (a GPIO
interrupt on its own CS pin); the queue time plus the measured 27 µs is
within 16 µs. `bus.i2c` records the transfer call time plus 33 µs, the
measured call-to-START latency (max 109 µs): an error under 80 µs, 0.8 %
of a 100 Hz tick and 1.6 % at 200 Hz, without an interrupt per exchange.

The aux samples its inputs when it prepares the next cyclic reply, and
reports each sample's time as an offset from the start of the **previous
cyclic** exchange (the one before the cyclic exchange carrying the reply);
mailbox exchanges between them don't count. DriveLink's
bus records when it started every exchange, and the node converts. Interrupt
latency adds a few µs of jitter on I2C, negligible at its rates. The host
sees ordinary DriveLink timestamps; no clock sync exists.

### 5.7 Transports

**Aux identity.** Each aux board has a build-time **board file** in its target
(§7): the transport, its pins, the pin table and the node id. The board file
may declare 1–3 **address strap** pins read at boot and added to the node id,
so identical boards can share one bus without separate builds. DriveLink's
`node_id` param must match; a reply with another node id is a lost cycle and a
`LinkDown` reason.

**SPI**

- DriveLink is master; mode and clock are `bus.spi` params. Start at 10 MHz;
  the ESP32-S3 slave allows up to 60 MHz
  ([spi_slave, IDF v5.5.2](https://docs.espressif.com/projects/esp-idf/en/v5.5.2/esp32s3/api-reference/peripherals/spi_slave.html)),
  and Phase 2 ran clean up to 60 MHz between two devkits on jumper wires (at
  80 MHz the slave's replies fail), so the real limit is the PCB and the F411.
- A transaction is as long as the longer of the two frames, padded to a
  multiple of 4 bytes, at most 256 bytes (to confirm). In a tick with a
  mailbox exchange the mailbox frames follow the cyclic ones from the next
  4-byte boundary, in the same transaction (§5.4).
- No data-ready line. A slave that is not ready produces a CRC or sequence
  miss, counted as a lost cycle.
- **Master cost** (Phase 2, ESP32-S3 at 1 and 2 kHz in a real-time task):
  zero-timeout queue 5 µs and fetch 2.5 µs (max 20 and 8), queue to CS edge
  26–27 µs (max 43).
- **ESP32-S3 slave:** its next transaction must be queued before the master
  clocks; after CS rises it needs about 18 µs to load the next reply, which
  is why a second transfer right behind the first can fail (§5.4).
- **F411 slave:** double-buffered replies (the buffer in flight is never
  written), and the SPI and its DMA are reset on every NSS edge so a clock
  glitch can't shift the frame.
- On the F411, use **SPI2 (PB12–15)**: SPI1 (PA4–7) collides with TIM2 and TIM3
  pins, and TIM5's channels exist only on PA0/PA1 (from the datasheet AF
  tables, to verify).

**I2C**

- DriveLink is master at **400 kHz** (Fast mode). The F411 has, as far as we
  know, no Fast-mode Plus I2C (to verify), so 400 kHz is the design target;
  S3-only buses may run faster, and the budget check uses the real clock.
- One exchange = write the request, repeated start, read the reply; in a
  tick with a mailbox exchange the mailbox request follows the command in
  the write and the mailbox reply follows the state in the read (§5.4). The
  reply is prepared before the exchange (§5.2), so the protocol never needs
  clock stretching; masters still tolerate a slave that stretches (the S3
  slaves stretched 1–6 µs at the read-address match, counted from ISR
  entry).
- 7-bit addresses 0x08–0x77, never the ROM bootloader's fixed address (§8).
- **Transfer time** (Phase 2, ESP32-S3 master with internal pull-ups): the bit
  estimate plus about 100–130 µs. A servo aux's cyclic exchange (29 B down,
  13 B up) takes 1.12 ms at 400 kHz, 2.62 ms with its mailbox frames packed;
  4.09 ms and 2.09 ms at 100 and 200 kHz.
- **Bus timeout:** the IDF master converts its timeout with `pdMS_TO_TICKS`,
  which rounds down to 10 ms ticks, so a timeout under two ticks expires
  anywhere from 0 to 10 ms early: Phase 2 saw failed transfers and 2–4 ms
  stalls that changed from boot to boot. `bus.i2c` passes at least two ticks
  (`msToTicksCeil(timeout) + 1`, as `imu.bno055` does).
- **Stuck bus:** DriveLink's transfers are bounded by the bus timeout. When
  SDA or SCL stays low, `bus.i2c` closes the driver, retains the port claim and
  uses open-drain GPIO to clock up to nine SCL pulses and issue STOP if the
  lines release. It bounds each wait for SCL to go high, records
  `BusRecovered`, and holds `BusFault` until the bus has reopened with both
  lines released. This sequence gives SCL time to pulse on S3, where the
  IDF 5.5.2 task-side clear proceeds to a register reset without a
  pulse-completion check. Phase 7 verifies the recovery diagnostics.
  Phase 12 captures the waveform with the digital fixture.
  The aux slave releases the bus itself when SCL stays low past a timeout
  (a timer on the F411, whose I2C has no hardware timeout) and resets its I2C
  peripheral. Phase 2: a line held low 100 ms cost three master resets and
  the bus was back 90–99 ms after the fault began; a master dying mid-read
  (SCL low 50 ms) one reset and 51–61 ms. In 4 of about 60 stuck-SDA runs
  the S3 master then read only zeros until the run ended, though the slave
  got every request. In IDF 5.5.2 the S3 fallback resets the controller's
  registers on the synchronous transfer error path. The cause of the
  zero reads remains unproven. After an abort or recovery, `bus.i2c` checks
  replies for 250 ms or three loop periods, whichever is longer. A valid
  reply from any node cancels the window. If only malformed replies arrived,
  it re-creates the driver and device handles at most once per second. An
  absent node contributes no evidence and can't hold the decision open.
- **Every I2C slave starts each reply at its first byte**, whatever the
  last transfer did: a master that read only part of a reply (a timeout,
  an abort, a bus clear) would otherwise shift every later reply.
- **ESP32-S3 slave:** a register-level slave (its own ISR on the
  controller), not the IDF slave driver. After a partial read the S3's TX
  path stays one byte behind for good (it sends the received address byte
  first), and only a peripheral reset clears it: neither a TX FIFO reset nor
  an FSM reset does, and the IDF driver v2 neither resets nor can be reset
  without deleting and re-creating it (236 µs and allocations per reply).
  The S3 slave therefore resets and reconfigures its I2C peripheral and
  preloads the next reply after every STOP of a transfer that touched it:
  addressed since the last reload, a byte gone from the preloaded TX FIFO,
  or a last reload that met a busy bus (15–24 µs typical with the reply
  build, 56 max, no allocation). The S3 raises transfer-complete for every
  STOP on the bus; after another aux's transfer it does nothing, so it
  never resets in front of the next aux's exchange.
- **F411 slave:** interrupt-driven, with the I2C errata of the F4 family in
  mind; the I2C pins must also be the ROM bootloader's I2C pins for recovery
  (§8, AN2606).
- Pull-ups are on the board, sized for 400 kHz; DriveLink's internal pull-ups
  are not enough on their own.

### 5.8 Bandwidth

Example load: 8 encoder motors, 4 servos, 8 GPIO, 4 ADC.

| | Raw I/O | Closed loop on the aux |
|---|---|---|
| Per cycle | ~32 B down + ~49 B up | ~45 B down + ~80 B up |
| Cycle rate | the control loop (1 kHz) | the command rate (100–200 Hz) |
| Load | ~650 kbit/s | ~100–200 kbit/s |

Mailbox exchanges come on top, only while messages flow.

Time per 1 kHz raw-I/O cycle (the bus budget allows 50 % of what the loop
leaves, §4.8):

| Bus | Time | Fits |
|---|---|---|
| SPI 10 MHz | ~80–95 µs with driver overhead | yes, even 2 kHz with 30+ channels |
| UART/RS485 3 Mbaud | ~270–330 µs | yes, one node per line |
| CAN FD 1/5 Mbit | ~230 µs | yes |
| Classic CAN 1 Mbit | ~1.4 ms | no: about 3–4 encoder motors per bus |
| I2C 400 kHz | ~1.9 ms | no |

**I2C sizing.** At 400 kHz a byte takes 22.5 µs, and the budget counts a
mailbox exchange (32 B each way, ~1.5 ms) for every node. A servo aux with 4
servos needs ~26 B down and ~12 B up, about 1 ms per cyclic exchange with
addressing, so ~2.5 ms with its mailbox (Phase 2 measured 1.12 ms and
2.62 ms packed): two such aux fit a 100 Hz loop's 5 ms. A closed-loop
motor aux at 100 Hz (~125 B per cycle, ~3 ms, ~4.5 ms
with its mailbox) fits one per bus; a second needs a slower loop. Raw-I/O
motors and encoders don't run on I2C anyway (§4.2).

## 6. Safety

### 6.1 Aux-side

- **Watchdog:** no valid command frame (one for the aux's layout and epoch,
  or the empty image; a wrong-epoch frame doesn't count, Phase 4b review,
  user decision 2026-12-03) for the effective timeout puts every
  channel in its safe state: motors PWM low (and the driver enable dropped),
  servos their fallback pulse. Frames run every tick, armed or not, so this
  watches the link and DriveLink's loop, separately from DriveLink's 200 ms
  command watchdog.
- **Timeout and loop rate:** loops run at 1–2000 Hz and new loops default to
  100 Hz. The **floor** is 3 loop periods + 5 ms (the same margin as
  DriveLink's stall detection) + the bus's exchange time for this node
  (cyclic + mailbox, from the §4.8 estimate). With `timeout_ms` = 0 (the
  default) the node uses the floor; it recomputes it at start, after CONFIGURE
  and when the loop's rate changes, which can happen only while disarmed, and
  signals the effective value. `timeout_ms` has a maximum of 1000 ms (like
  `watchdog_ms`), so a hung DriveLink can't leave a motor running longer. An
  explicit `timeout_ms` below the floor, or a floor above the cap (a slow
  loop with a slow bus), raises `TimeoutTooShort`, which blocks ARM. The aux
  gets the effective value in CONFIGURE; a recomputed value reaches it by a
  new CONFIGURE, which runs only while disarmed.
- **The trip latches.** After a watchdog trip, every motor channel (raw and
  closed-loop) stays forced, and STATUS bit 0 stays set, until a frame
  carries an arm generation strictly newer than the one active at the trip.
  Frames that resume with the same generation release nothing: DriveLink's
  stall check samples only every 10 ms, so a short stall can trip the aux
  without DriveLink disarming. Servos return to their commanded output as
  soon as frames return. The latch also clears when the aux **drops its
  configuration** (the empty-image transition, or its own reboot): DriveLink
  rebooted, and its arm generation, kept in RAM, restarted, so a "newer"
  generation could be up to 32k arms away. Every output is off by then and
  nothing runs before a new CONFIGURE, START and a clear force bit. A new
  START alone keeps the latch (added in Phase 4, user decision 2026-12-03).
- **No reconfiguration while a motor runs (Phase 4, user decision
  2026-12-03):** DriveLink sends CONFIGURE and START after the first START
  only while disarmed; the aux also refuses them (REJECTED, wrong state)
  while any motor channel is released.
- **Driver enable:** on only while the aux is configured, the latch is clear
  and at least one motor channel is released (Phase 4).
- **A channel that fails to open** keeps its fault bit and stays off until
  the next START; the bit never toggles.
- **Motor reversal (new safety rule):** on any sign change the aux writes zero,
  waits at least one PWM period, then changes DIR and applies the new duty,
  whatever frames arrive. DriveLink's shared logic keeps its own zero tick, but
  a lost frame or tick jitter could otherwise skip it. The aux HAL otherwise
  keeps `motor_hal`'s contract (DIR is written only with a nonzero compare
  value).
- **Unconfigured:** after reset and until START every output is off or
  high-Z. **Only DriveLink can re-arm**: the aux releases a motor only on a
  frame with the current arm generation and a clear force bit, and after a
  watchdog trip only on a strictly newer arm generation. The aux bootloader
  drives no outputs at all.

### 6.2 Hardware

- The aux drives its motor drivers' enable pin and drops it on watchdog,
  disarm or fault. A board-level e-stop chain cuts the driver enable in
  hardware and covers a hung aux.
- **NRST per aux, BOOT0 per bus.** STM32 NRST is bidirectional (an aux's own
  watchdog or brownout reset pulls it low), so it is never shared: one
  open-drain NRST line per aux. BOOT0 is read only at reset, so one BOOT0 line
  per bus serves all its aux (§8 for how a recovery uses them).
- **Board pulls.** While DriveLink itself reboots, its NRST and BOOT0 lines
  float: each BOOT0 line needs a pull-down and each NRST a defined level, or a
  DriveLink reset could start an aux's ROM bootloader. On the F411, BOOT1/PB2
  must be low at reset. Every aux output pin needs a pull-down (or a driver
  default) so high-Z means off.
- **Pins that are unsafe at reset.** STM32 JTAG/SWD pins have internal pulls
  during and after reset (PA15, PA13, PB4 up; PA14 down; from RM0383, to
  verify). The pin table marks such pins, and the aux refuses them for outputs.

### 6.3 Link loss (new safety rule)

- **Disarmed:** while the link is not cyclic, `LinkDown` blocks ARM. It clears
  by itself.
- **Armed:** lost cycles past the effective timeout, an aux reset, or a reply
  flag (watchdog tripped, unconfigured, epoch mismatch) raise `LinkLost`
  (`disarms`): the whole DriveLink disarms and latches Fault, like a local
  `DriverFault`. With the request direction broken and replies still
  arriving (SPI MOSI cut), the replies echo no request, fail the SEQ rule and
  end in the timeout, which the aux's watchdog shares. The watchdog flag
  matters when DriveLink's loop stalls past the timeout: the aux trips, but
  its replies stay good. The aux independently reaches its safe states.
- **Armed implies cyclic (added 2026-12-04, Phase 5a review):** armed while
  the link is not cyclic also raises `LinkLost`, since an ARM can race a
  session restart (the core checks `LinkDown` before the node raises it), and
  CONFIGURE, START and the switch run only while disarmed: a HELLO answered
  while armed waits for the disarm, a CONFIGURE or START answered while armed
  holds the link down and starts over.
- **Clearing (changed 2026-12-03):** `LinkLost` clears once DriveLink has
  disarmed. The Fault stays latched until ACK_FAULT, which the core refuses
  while a `disarms` code is active, and `LinkDown` keeps ARM blocked while
  the link is not cyclic. So an aux that dies while armed and never returns
  blocks ARM, but never holds the device in Fault until a reboot.
- **Shared bus:** a stuck I2C bus loses cycles for every aux on it at once;
  each node acts on its own rule, and each aux falls back on its own watchdog.
  Software recovery (§5.7) is the only containment; there is no isolation
  hardware.

## 7. Aux firmware

```
aux_controller/
  common/            pure C++20 (drivelink::aux_common): session, channels,
                     watchdog, reversal rule, pin-table checks, transport and
                     HAL interfaces
  bootloader/        pure C++20 part of the aux bootloader: link subset, image checks
  targets/
    esp32s3/         ESP-IDF project: SPI and I2C slave, MCPWM/PCNT/LEDC HAL
      boards/        board files
    stm32f411/       CMake + arm-none-eabi, STM32 LL: SPI slave + DMA, I2C slave,
                     TIM HAL, bootloader build
      boards/        board files
  test/
    support/         shared test library (drivelink_aux_test_support): FakeBus, FakeHal, test boards
    native/          native tests of common/ and bootloader/
```

No file or folder may be named `aux` (with or without an extension): AUX is a
reserved device name on Windows, and Git for Windows refuses such paths.

- The link protocol and channel definitions come from `protocol/`. The pure
  part builds natively for tests and vdev.
- **Transport interface.** `common/` sees a transport as "a request arrived,
  here is the prepared reply, an exchange started at t". SPI and I2C slave
  drivers live in the targets; `common/` never knows which one it runs on.
- **Board files** pick the transport, its pins, the pin table, the node id and
  the address straps, at build time. The aux stores no channel configuration.
- Each target's **pin table** lists pins, the peripherals and alternate
  functions each can serve, and unsafe reset states, and is checked against
  DriveLink's choice at CONFIGURE. The transport's own pins are never offered.
  Channels on one timer share its frequency, so the aux refuses a
  `pwm_freq_hz` that differs from the timer's other channels.
- STM32 encoder input filtering maps `glitch_ns` to the timer's input filter as
  closely as the hardware allows.

## 8. Aux firmware updates

- **Our own aux bootloader** handles normal updates. It sits in its own flash
  sectors, is never written by a field update, and speaks a subset of the aux
  link (HELLO with the bootloader flag, mailbox exchanges) on the board's own
  transport. It writes the app region and starts the app only after its
  SHA-256 checks out. The link pins need not be ROM-bootloader pins for this.
- **Entering it:** the app jumps to it on a mailbox request; a hung app is
  reached by pulsing NRST, after which the bootloader waits a short window for
  DriveLink before starting the app. It drives no outputs.
- **A new core family (the next core version)** for single-image targets: BEGIN (node,
  size, SHA-256), WRITE (offset, bytes), FINISH, ABORT, STATUS. It borrows
  OTA's offset, resume and SHA rules but none of its dual-slot, CONFIRM,
  rollback or IDF image parts. All mutations require disarmed.
- **A background job** on the node does the work, not `core_cfg`: F411 sector
  erases take seconds. The loop hands the bus to the job while disarmed (one
  device must not be used from two tasks), cyclic exchange pauses for **every
  aux on that bus**, not only the target, and `LinkDown` blocks ARM until they
  are back.
- **ROM recovery.** The STM32 ROM bootloader stays as recovery for an aux whose
  own bootloader no longer answers. DriveLink drives it over **every bus type
  it supports**, each with that bus's ROM protocol (SPI AN4286, I2C AN4221;
  USART AN3155 later). Recovering aux X, disarmed only: hold every other aux
  on X's bus in reset through its NRST (outputs high-Z, so safe; those nodes
  show `LinkDown`), raise the bus's BOOT0, pulse X's NRST, run the ROM
  protocol, lower BOOT0, pulse X's NRST again so it boots its own firmware,
  release everyone. Only X is ever in ROM mode, so the
  ROM bootloader's fixed I2C address can't clash. The ROM bootloader can't be
  bricked, and readout protection level 2 would disable it: the aux must never
  set RDP 2.
- **Board constraint from ROM recovery:** the link must sit on pins the ROM
  bootloader serves for that bus (for example SPI2 PB12–15; the I2C pins from
  AN2606, to verify).
- On a version mismatch the node blocks ARM (`VersionMismatch`) until the aux
  is updated.
- The ESP32-S3 aux used for bring-up is flashed by hand over its USB.
- **Wire change:** firmware, host library, CLI, agent, GUI, ROS, vdev, the
  Python HIL reference and `docs/protocol/` change together (the next core
  version). The feature branch bumps it once (Phase 10); Phase 11 changes the
  same unreleased family without another bump, as nothing ships before
  promote (a user decision, 2026-12-03). If a sync from `main` takes that
  version number first, Phase 10 takes the next one.

## 9. Closed-loop aux motors

Closed loop is the **preferred way to run aux motors**. Raw I/O comes first
because it proves the aux drivers, session and safety rules while DriveLink's
existing controller does the control; closed loop follows straight after the
two-devkit HIL and before the F411, so the F411 target is built with both. Raw
I/O stays for open-loop motors, servos, and encoders that DriveLink-side logic
needs directly.

The bus decides how smart a channel must be. Raw I/O needs a cycle at the
control loop rate and a real-time bus; a closed-loop channel needs only the
command rate, which fits I2C, classic CAN or a shared RS485 line (§5.8).

### 9.1 Host type

**`controller.aux_cascade_pid`**, one instance per motor, `realtime: any`, so
it runs on SPI or I2C.

- **Params:** a required `node` ref; the motor's and encoder's aux pins and
  hardware params (as `actuator.aux_pwm_dir` and `feedback.aux_quadrature`
  have them, plus the twins' scaling, invert and duty cap); `control_hz`
  (default 1 kHz, `locked_while_armed`); `telemetry` (basic or full,
  `locked_while_armed`); and the **same items as `controller.cascade_pid`**:
  `mode`, `vel.*`, `pos.*`, `duty_limit`, `velocity_limit`, the `duty_sp`,
  `velocity_sp` and `position_sp` inputs, the `reset_integrators` action.
- **Signals:** the cascade's (`position`, `velocity`, `duty`,
  `velocity_target`, `waiting_for_command`, and with full telemetry each PID's
  error, P, I, D and `*.integrator`), as last reported, plus "params pending"
  and the age of the last state.
- The items copy `controller.cascade_pid`'s **names, flags, units and
  ranges** (a native test compares the two definitions): the Tune page picks
  controllers by `testgen`-flagged inputs and groups `tune`-flagged gains by
  name prefix, and identify needs `<prefix>.kp/.ki` and the signal units.
- ROS joints, the Tune page, capture and test generation work by name, as with
  a local motor.
- No feedback interface: a ref accepts only an instance of its category, so a
  `feedback` ref can't name a `controller.*` instance. Odometry from a
  closed-loop aux motor is an open point (§13).

### 9.2 Control on the aux

- The aux builds the **same cascade and estimator libraries** as DriveLink
  (§4.2), so the behaviour matches `controller.cascade_pid` by construction:
  bumpless mode switch, hold until a fresh command after a mode change or ARM,
  limits, no windup.
- The aux runs the cascade from **its own hardware timer** at `control_hz`,
  with its own measured dt, independent of the bus. New setpoints apply at the
  next control tick after they arrive. The aux refuses a rate it can't serve
  at CONFIGURE (per-channel answer).
- The motor still goes through the aux's own PWM/DIR driver, so the
  **reversal rule** and the driver enable apply unchanged.

### 9.3 Commands, params and telemetry

- **Cyclic command, per closed-loop channel:** mode, the active setpoint, and a
  **command counter** that DriveLink bumps on each fresh command (an input
  receipt newer than the mode-change or ARM boundary). The aux treats a
  counter change as the fresh command the cascade waits for, so the
  fresh-command rules run in step with DriveLink's receipts. The motor force
  bit and arm generation work as for raw-I/O motors (§4.4).
  On a new arm generation or mode, the first command establishes a counter
  baseline. DriveLink sends that boundary until a cyclic reply echoes its
  SEQ, then forwards the latest post-boundary receipt. The arm boundary
  carries force. This lets the aux distinguish new input from a
  pre-transition counter it missed on the bus.
- **Gains and limits** travel as a complete mailbox snapshot when they
  change. The aux applies it at the next control tick and acknowledges it;
  "params pending" shows the gap. DriveLink answers the host when the local
  param write completes. Tune, Identify and test generation wait for the
  latest aux acknowledgement before starting, using the controller's
  read-only `params_ready` action by descriptor name. After an aux reset or a
  reconfiguration DriveLink sends the snapshot again before START, and the
  aux acknowledges that it has staged it for the configured epoch.
- **Cyclic state, per closed-loop channel:** the basic signals, or the full
  set, as `telemetry` says; the level sets the frame layout, which is why it is
  `locked_while_armed`. Signals arrive at the bus rate: full rate on SPI with a
  1 kHz loop, coarser on I2C.
- `reset_integrators` is a mailbox request.

### 9.4 Safety

- On a watchdog trip, disarm, force bit or fault, the aux resets the cascade
  and forces the motor's PWM low, as for raw-I/O motors (§6.1). After that it
  needs the current arm generation (after a watchdog trip, a strictly newer
  one), a clear force bit and a fresh command before it drives again.
- `LinkLost`, `LinkDown` and the automatic timeout apply unchanged; the
  watchdog floor uses the node's loop, not `control_hz`.
- DriveLink's 200 ms command watchdog still covers the host: when it stops
  DriveLink, the force bits stop the aux. `controller.aux_cascade_pid` is on
  the core's emergency list through the per-type flag (§4.4), so its force
  bit is set by `emergencyStop()` itself, also when its own loop stalls.

## 10. Testing

| Layer | What | Where |
|---|---|---|
| Native | Codecs (round-trip, exact length, malformed input), fragmentation, session, watchdog, epoch handling, the reversal rule; the refactored local and aux types against fakes; the estimator with skipped samples; the extracted cascade library (the existing `controller.cascade_pid` tests, unchanged), the aux closed-loop channel against a fake HAL (command counter, param acknowledgement and resend, stop on watchdog and force) | `protocol/test/`, `firmware/test/native/`, `aux_controller/test/native/` |
| Native: transport conformance | One suite that runs the common node and aux code over a fake bus and checks every transport the same way: lost, corrupted, late and stuck exchanges, node id mismatch, mailbox under loss, exchange-start offsets, the bus budget and the automatic timeout. Fake SPI and I2C drivers add their bus-specific cases (I2C stuck lines and recovery, NACK, a partial read, SPI padding, the packed mailbox frames). | `firmware/test/native/`, `aux_controller/test/native/` |
| vdev | The pure aux firmware core behind an in-process bus (a bus type only vdev registers, with no pin params, as vdev has no pins; named in Phase 5), so host, CLI, GUI and ROS workflows can use aux instances without hardware | `host/vdev/` |
| HIL | Two ESP32-S3 devkits wired for **SPI and I2C at once**, each board file picking the transport. Every check runs on both: lost-cycle rates, watchdog trip, servo fallback, reset recovery, link loss while armed, request-direction cut (MOSI or SDA), I2C stuck-bus recovery, the I2C address straps | bench checks in [the hardware checklist](../hardware-checklist.md) |
| HIL closed loop | The motor with its encoder under `controller.aux_cascade_pid` on SPI and on I2C: step responses against the same motor under local `controller.cascade_pid`, mode switches, gain changes while running, watchdog trip and link loss while moving, Tune page and ROS by name | bench checks in the hardware checklist |
| HIL later | The same checks on the F411, both transports and both motor paths; two aux on one I2C bus (an S3 aux and the F411); own-bootloader updates and ROM recovery on each bus | Phases 9–11 |

Repo checks: `aux_controller/` needs `tools/validate.py` checks and CI jobs (the
arm-none-eabi toolchain for the F411, ESP-IDF for the S3 target, the native
tests), and `tools/version.py` must cover the aux builds, the bootloader
included.

## 11. Capacity notes

- **ESP32-S3 aux:** the same peripherals as DriveLink (6 MCPWM operators, 4 PCNT
  units, 8 LEDC channels, 2 I2C). Good for link bring-up, not as the long-term
  expander.
- **STM32F411 aux:** encoder mode takes a whole timer. A realistic split is 4
  encoders (TIM2–5), TIM1 for 4 motor PWMs at one shared 20–25 kHz, and TIM9–11
  for 2 more PWMs and 2 servos at 50 Hz: about **4 encoder motors + 2 open-loop
  motors + 2 servos** per SPI aux. An I2C F411 aux carries servos (and later
  GPIO, ADC or closed-loop motors). Pin conflicts between timers, SPI, I2C
  and the ROM-bootloader pins narrow the choice (§5.7). No CAN.
- **Next step up:** an STM32G474 (more timers, HRTIM, FDCAN) as another target,
  with no change to this design.

## 12. Phases

The phases, their scope and the workflow are in the
[implementation plan](implementation.md); progress is in [status.md](status.md).
In short: the protocol library and a spike of both buses first, then the core
hook with the shared module, cascade and estimator libraries, the aux common
code, DriveLink's buses and node with the raw-I/O types, the S3 target and the
first two-devkit bring-up; then the closed-loop motor, the F411 target, the
aux bootloader with updates (the next core version), and ROM recovery.

Later: GPIO and ADC types, UART/RS485 and CAN transports, moving `imu.bno055`
onto `bus.i2c` ([#153](https://github.com/taruntom1/drivelink_v2/issues/153)),
an aux-side high-rate capture (§13).

## 13. Open points

- Type ids and final type and code names.
- Whether the aux-update job streams straight to the bootloader or stages the
  image in DriveLink first (PSRAM, or flash), and how that interacts with a
  pending DriveLink OTA.
- The aux bootloader: its flash layout on the F411, the length of its wait
  window after reset, and whether the ESP32-S3 aux gets one or keeps USB
  flashing.
- The PCB's maximum SPI clock (two devkits on jumper wires ran clean to
  60 MHz, Phase 2).
- A packed transfer the aux didn't expect (it missed command n). Decided in
  Phase 4 (2026-12-03): the aux decodes only the cyclic command, ignores the
  bytes after it, counts it, and keeps its prepared mailbox reply for the
  next announced exchange, the same on every bus. Its reply past the cyclic
  frame fails DriveLink's mailbox CRC and the window resends; Phase 4b's and
  Phase 5's conformance cases check both sides.
- The maximum cyclic frame length a transport allows. The v2 link caps a
  layout at 16 channels, a 157-byte command and a 241-byte state (room for
  four full-telemetry channels). The mailbox frame is 32 bytes.
- The pin budget of a board with both an SPI and an I2C aux bus (10 pins with
  one aux each).
- How the GUI shows aux pin numbers (STM32 port/pin names).
- Whether an aux-side capture ring at `control_hz` is needed for tuning
  closed-loop motors on I2C (a capture wire change), once bench tuning at the
  bus rate has been tried.
- Extensions of the closed-loop class (a current loop, feedforward, position
  limits) and how they stay shared with `controller.cascade_pid`.
- How a setpoint's age is judged on the aux, if DriveLink's command watchdog
  and the force bits turn out to be too coarse.
- How DriveLink-side logic (odometry) gets a closed-loop aux motor's position
  and velocity: refs check categories, so `controller.aux_cascade_pid` can't
  serve a `feedback` ref. Options: a core change so refs check interfaces
  (a definitions and generator change, asked about first), or a companion
  feedback instance.
- Brake versus coast for aux motors, if the PCB's drivers support it (the local
  twin has no such param today).
- **Unverified facts:** the F411 ROM bootloader's SPI and I2C pins and its I2C
  address (AN2606); the F411 JTAG pin pulls at reset (RM0383); the F411 timer,
  SPI and I2C alternate-function pins (datasheet); that the F411 has no
  Fast-mode Plus I2C; that the ESP32-S3 ROM loader has no SPI-slave mode.
