# Auxiliary controller — Design

Status: design agreed 2026-11-30; nothing implemented. Decisions came from a
brainstorm held first without the code, then re-checked against the code and
revised after an independent review. Where the code or the review changed a
decision, the table says so.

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
- **Bus-independent.** The transport is separate from the link protocol and the
  channel model. SPI comes first; UART/RS485 and CAN (FD) can follow.
- **Multi-target.** The aux firmware runs on several MCUs: a second ESP32-S3 for
  bring-up, then STM32F411.
- **Safe on its own.** The aux reaches its safe states without DriveLink's help.

## 2. Decisions

| Topic | Decision | Note |
|---|---|---|
| Aux purpose | More encoder motors, servos and actuators; sensors and plain GPIO/ADC later | |
| Smartness | The protocol has two channel kinds: **raw I/O** (the loop closes on DriveLink) and **closed-loop motor** (the aux runs the PID). Raw I/O is built first. | Changed: was "hybrid per channel, PID on the aux". Bandwidth in §5.7. |
| Host model | One **node instance** per aux plus **aux module types** that reference it | From the code |
| Logic reuse | The pure logic of `pwm_dir`, `quadrature` and `servo_pwm` is **parameterised** (item ids, diag codes, backend factory); local and aux types are two instantiations | From the review |
| Bus | **SPI first**, DriveLink as master, behind a transport interface | Kept after re-check (pin cost, §4.7) |
| Frame (SPI) | One fixed-length, full-duplex frame per exchange, with a mailbox slot. The protocol layer defines the mailbox as a **fragment stream** that each transport carries its own way. | |
| Cycle clock | Clocked by the **node's loop tick**, using a new **core end-of-tick hook** | From the code |
| Timestamps | The aux reports each sample's time **relative to the previous exchange's CS edge**; DriveLink converts to its own clock. No clock sync. | Refined by the review |
| Lost samples | The encoder seam reports **"no new sample"**; the estimator skips it and uses the real time between samples. Only the link rule disarms. | From the review |
| Aux count | **Design for several, build one**: a node id in every frame, one node instance per aux | |
| Board wires | SPI (4) + **NRST + BOOT0**, no data-ready line | |
| HW enable | The aux drives its own **driver enable**; a board-level **e-stop chain** cuts it in hardware | |
| Config ownership | **Aux describes, DriveLink configures.** The aux stores no config. | Kept |
| Aux pins | **DriveLink picks aux pins** (params of the aux types); the aux validates them against its own pin table | |
| Safe states | The **twins' existing behaviour**: motors force PWM low; servos follow `disarm_mode`. Servo channels carry **output + fallback pulse every frame**. All outputs off before configuration. | Refined after reading `mod_servo` |
| Motor reversal | **The aux enforces it**: zero, at least one PWM period, then DIR | New safety rule, from the review |
| Aux watchdog | `timeout_ms`, default 20, **at least 3 loop periods + 5 ms** | Refined by the review |
| Link loss | Two codes: **`LinkDown`** (`blocks_arm`, whenever not cyclic) and **`LinkLost`** (`disarms`, raised only while armed) | New safety rule; split after the review |
| Aux absent or refusing | Instances always run; **latched `blocks_arm` codes** clear by themselves | Differs from local hardware types on purpose |
| Aux reset, disarmed | **Position stays continuous** through a per-channel count offset | From the review |
| Aux updates | A **new aux-update core family**; DriveLink flashes the aux through its ROM bootloader in a background job | Wire change: core v12 → v13. Changed from "extend OTA". |
| Repo | This repo: link protocol in `protocol/`, aux firmware in `aux_controller/`, one `VERSION` | |
| Firmware stack | Vendor SDK + thin own HAL (ESP-IDF on the S3, STM32 LL/HAL on the F411); transport and channels behind our own C++ interfaces | Kept |
| First channel types | Aux PWM/DIR motor, aux quadrature encoder, aux servo | GPIO and ADC later |
| Pin budget | The two **open-loop motors move to the aux**, freeing 4 DriveLink pins | |
| Tests | Native with a mock transport; simulated aux in vdev; two-devkit HIL; F411 HIL later | |

## 3. Overview

```mermaid
flowchart LR
    Host["Pi agent / ROS / GUI"]
    subgraph DL["DriveLink (ESP32-S3)"]
        Core["Core: layout, loops, safety"]
        Ctl["controller.cascade_pid"]
        AuxTypes["aux module types<br/>(aux PWM/DIR, aux quadrature, aux servo)"]
        Node["node instance<br/>(link protocol, SPI master)"]
    end
    subgraph AUX["Aux (ESP32-S3 / STM32F411)"]
        Slave["transport (SPI slave)"]
        Link["link protocol<br/>(cyclic image + mailbox)"]
        Ch["channel drivers"]
        HAL["target HAL"]
    end
    Host <-->|"serial (unchanged)"| Core
    Ctl --> AuxTypes
    AuxTypes <--> Node
    Node <-->|"SPI + NRST + BOOT0"| Slave
    Slave --> Link --> Ch --> HAL
```

The host only ever sees DriveLink's types, instances and items. A
`controller.cascade_pid` wired to an aux actuator and an aux feedback works as
it does with local hardware, including tuning, capture, test generation and
ROS joints.

## 4. DriveLink side

### 4.1 Node type

One instance per aux board. Proposed name `link.aux_spi` (one type per
transport, so each has only its own params); type id to be assigned.
`realtime: required`. Every aux instance that references it runs in the same
real-time loop (refs must share a loop, `layout_validation.cpp`).

- **Params:** SPI pins `sclk`, `mosi`, `miso`, `cs`, plus `nrst` and `boot0`
  (GPIO-flagged, DriveLink's pin policy, `reboot_required`); `spi_mode` and
  `spi_clock_hz` (`reboot_required`, default mode 0 and 10 MHz, raised after
  measuring); `node_id`; `timeout_ms` (the aux watchdog, default 20,
  `locked_while_armed`, §6.1).
- **Signals:** link state (enum: down, hello, configuring, cyclic), good and
  lost cycle counts, the age of the last good reply, the aux's link version,
  its build id (u32 words), its MCU kind, its reset count as seen by DriveLink,
  and the last config refusal reason.
- **Diag codes** (latched codes carry no args, so reasons go into records or
  signals):

| Code | Kind | Flags | Meaning |
|---|---|---|---|
| `InitFailed` (1) | record | | the node's own start failed (SPI bus, pins) |
| `LinkDown` | latched | `blocks_arm` | the link is not cyclic: no aux, HELLO not done, config not accepted, too many lost cycles |
| `LinkLost` | latched | `disarms` | raised **only while armed**: lost cycles past `timeout_ms`, an aux reset, or a reply flag (watchdog tripped, unconfigured, epoch mismatch). Clears when the link is cyclic again; ACK_FAULT is still needed. |
| `VersionMismatch` | latched | `blocks_arm` | the aux speaks another link version or runs another firmware `VERSION` |
| `TimeoutTooShort` | latched | `blocks_arm` | `timeout_ms` is below 3 loop periods + 5 ms |
| `AuxReset` | record | | the aux's session id changed; args: old and new reset count |
| `ConfigRejectReason` | record | | the aux refused a channel; args: instance and reason |
| frame CRC, sequence and timing errors | counters | | |

A `disarms` code latches Fault on every raise, even while disarmed
(`docs/protocol/diag.md`), and a code's flags are fixed. That's why the two
link conditions are separate codes, and why `LinkLost` is raised only while
armed (the node learns the arm state from `onArmTransition`).

### 4.2 Aux module types and the refactor

| Aux type | Local twin | Shared logic |
|---|---|---|
| `actuator.aux_pwm_dir` | `actuator.pwm_dir` | `mod_motor` PWM/DIR logic |
| `feedback.aux_quadrature` | `feedback.quadrature` | `mod_motor` quadrature logic and velocity estimator |
| `actuator.aux_servo_pwm` | `actuator.servo_pwm` | `mod_servo` servo logic |

- **Refactor (Phase 3).** Today `PwmDir`, `Quadrature` and `ServoPwm` sit in
  anonymous namespaces and hard-code their generated item ids, `kDesc`, diag
  source and the link-time `hw::open…` factory. Each becomes a class taking a
  small traits struct (item ids, diag codes, backend factory), and the local
  and aux types are two instantiations. Native tests run both.
- Each aux type has its **own type id and diag source** (sources resolve from
  the type), and the **same items as its twin**, except that the pin params
  become aux pin params (u8, not GPIO-flagged, encoded as the aux reports them
  in HELLO, §5.4), plus a required `node` ref.
- `actuator.aux_pwm_dir` and `feedback.aux_quadrature` implement the same C++
  interfaces (`kActuatorInterface`, `kFeedbackInterface`), so
  `controller.cascade_pid` wires to them unchanged, and ROS joints and the
  Tune page find the same names. `actuator.aux_servo_pwm`, like its twin, has
  no actuator interface; it is effectively `realtime: required` because the
  node is.
- **Aux backend.** `write` and `writeDuty` store into the channel's slot in the
  node's command image; `forceLow` and `stop` set its force state. The slots
  are **atomic**, because the monitor calls `forceLow`, `stop` and `writeDuty`
  (`servo_pwm.cpp:418`) concurrently with the loop. `read` takes the count from
  the latest reply. Channel fault bits in the reply surface as backend `write`
  or `read` errors, so the shared logic raises its own `DriverFault` or
  `ReadFailed` as it does locally.
- So almost **no params cross the link**: the duty cap, invert, the zero tick
  on reversal, servo angle-to-pulse mapping, `trim` and slew limiting all stay
  in the shared logic on DriveLink. Only the hardware setup crosses at
  CONFIGURE (pins, `pwm_freq_hz`, `glitch_ns`, pull-ups, all already
  `reboot_required`), and servo safe outputs travel in every frame (§4.4).

**Seam changes**

| Seam | Change | Local backend |
|---|---|---|
| `QuadratureCounter::read` | returns the count, the sample time, and whether it is a new sample | always new, sampled at tick start; behaves exactly as today |
| Velocity estimator | on "no new sample" it keeps its estimate and adds the tick's dt to the next interval; it uses the real time between samples | unchanged results |
| `ServoOutput` | gains `setFallback(ticks)`, called by the shared logic whenever its park snapshot changes | no-op |

The servo seam keeps its 14-bit ticks; the aux backend converts them to
microseconds for the wire, and the aux converts microseconds to its own timer.

### 4.3 Tick timing, the core hook and the SPI master

The core gets an **end-of-tick hook** for instances: a new optional `Instance`
method called after every module of the loop has ticked and before
`m_groups->endTick` (`loop.cpp`). Within one tick of the node's loop:

1. **Tick start, node:** take the reply of the previous exchange with a
   zero-timeout fetch of the finished transaction. A reply that is not
   finished or fails its CRC is a **lost cycle**: every aux feedback reports
   "no new sample" this tick.
2. **Module ticks:** aux feedback reads, the controller runs, aux actuators
   write their slots.
3. **End-of-tick hook, node:** queue the next exchange with zero timeout. It
   carries this tick's commands.

Commands reach the aux about one transfer time after the tick; feedback is
about one tick older than local feedback.

The hook is a core API change: native tests, the core README, and the
real-time rules (bounded, no allocation, no blocking).

**ESP-IDF SPI master in the loop** ([spi_master, IDF v5.5.2](https://docs.espressif.com/projects/esp-idf/en/v5.5.2/esp32s3/api-reference/peripherals/spi_master.html)):
queuing and fetching with zero ticks are nonblocking queue operations. Buffers
are allocated at start, DMA-capable internal RAM, 4-byte aligned, lengths a
multiple of 4; set `SPI_TRANS_DMA_BUFFER_ALIGN_MANUAL` so a bad buffer is an
error rather than a hidden reallocation. Enable `CONFIG_SPI_MASTER_ISR_IN_IRAM`
so transfers continue while flash writes stall the cores. An interrupt
transaction costs about 26 µs of overhead. The device is used only from the
loop task in normal operation; aux updates hand it over while disarmed (§8).

**When frames stop.** A paused action returns before module ticks
(`loop.cpp`), and `Core::stop()` calls `emergencyStop()` after the loops are
disabled (`core.cpp`). In both cases no exchange is queued, and the aux falls
back on its own watchdog. A paused loop is not an aux reset: the node keeps the
session, counts the gap and resumes.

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

### 4.5 Absent, late or refusing aux

The node and aux instances **always start**; aux hardware errors never fail
`start()`. Instead:

- No link, a refused config, or too many lost cycles: `LinkDown` (`blocks_arm`).
  A different link version or firmware `VERSION`: `VersionMismatch`.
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
known count and re-primes the estimator. Motion during the reset itself is
lost; the `AuxReset` record and the node's reset count make that visible.

### 4.7 Pin budget

SPI + NRST + BOOT0 costs 6 DriveLink pins. The two **open-loop motors move to
the aux** (no encoder, so the extra tick of latency costs nothing), freeing 4
pins; with the ~3 already free that covers the link. If our PCB also avoids
GPIO 38/48 (an RGB LED on some devkits, `docs/bench.md`), only 5 are free and
one more must be found. DriveLink keeps its four encoder motors local.

## 5. Aux link protocol

### 5.1 Layers

| Layer | Owns | Lives in |
|---|---|---|
| Transport | Moving one exchange (SPI), frame (UART) or set of messages (CAN); its own integrity check where the bus has none | DriveLink node backend; `aux_controller/targets/*` |
| Link protocol | The cyclic image, the mailbox fragment stream, the session (HELLO, CONFIGURE, START) and the watchdog semantics | `protocol/` (pure C++20, both ends) |
| Channel model | Channel classes, their config records and their cyclic fields | `protocol/` (shared definitions) |

The link protocol has its **own version byte** (aux link v1), independent of
core, time and diag, as those are of each other. Peers with different versions
refuse each other: no backward compatibility, as everywhere in the repo. The
firmware `VERSION` is compared too (§4.5).

### 5.2 Cyclic image

- **Command (DriveLink → aux):** version, node id, sequence (u8), arm
  generation, flags, motor force bits, config epoch, then one fixed field set
  per configured channel (motor: duty as i16; servo: output and fallback as
  u16 µs).
- **State (aux → DriveLink):** version, node id, the sequence of the **previous**
  command (full-duplex SPI can't echo the current one), aux session id (changes
  on every aux boot), config epoch, status flags (watchdog tripped,
  unconfigured, per-channel fault bits), then one field set per channel
  (encoder: count as i32 and its sample time, §5.5).
- The **layout** of both images follows the configured channel list, which
  DriveLink sends in CONFIGURE. Both sides check the config epoch in every
  frame, so a frame built for an old layout is never applied.

### 5.3 Mailbox as a fragment stream

The protocol defines mailbox messages (request/response, with a message id) and
splits them into **fragments** with a small header (message id, offset or
index, last-fragment flag). Each transport carries fragments its own way:

- **SPI:** a fixed 16–32 byte mailbox slot in every frame, each way. At 1 kHz
  that moves about 24 kB/s.
- **UART/RS485 (later):** fragments, or whole messages, in their own frames
  with the existing framing (`protocol/framing.hpp`).
- **CAN (later):** fragments in their own message ids, below the cyclic ids in
  priority.

### 5.4 Session

1. **HELLO** (aux → DriveLink, after reset): link version, firmware `VERSION`
   and build id, MCU kind and unique id, maximum frame length, and the **pin
   table**: each pin's encoding (an STM32 pin as `port << 4 | pin`, an ESP32
   pin as its GPIO number), the channel classes it can serve with the
   peripheral instance (for example "encoder A on TIM2"), and whether its reset
   state is unsafe for an output (§6.2).
2. **CONFIGURE** (DriveLink → aux): the node settings (watchdog timeout), then
   one record per channel: class, pins and hardware params. The aux validates
   **every** record (pin exists, serves the class, no conflict, peripheral free,
   frequency compatible with the timer's other channels) before it changes
   anything, and answers per channel.
3. **START** (DriveLink → aux): cyclic exchange begins with the new config
   epoch. Until frames carry the current arm generation and release a
   channel, every output stays off.

An aux reset (a new session id) while disarmed restarts the session
automatically. Aux-side error counters run over the same mailbox.

### 5.5 Sampling and timestamps

The aux can't know when the exchange its reply rides in will start: the reply
is loaded before CS falls, and DriveLink's end-of-tick hook moves with module
run time. So the aux **captures the CS edge** of each exchange (EXTI or a timer
capture on NSS), samples its inputs when it prepares the next reply, and
reports each sample's time as an offset from the **previous** exchange's CS
edge. DriveLink timestamps the start of every exchange it queues and converts.
The host sees ordinary DriveLink timestamps; no clock sync exists.

### 5.6 SPI specifics

- DriveLink is master; mode and clock are node params. Start at 10 MHz; the
  ESP32-S3 slave allows up to 60 MHz
  ([spi_slave, IDF v5.5.2](https://docs.espressif.com/projects/esp-idf/en/v5.5.2/esp32s3/api-reference/peripherals/spi_slave.html)),
  so the real limit is the PCB and the F411.
- Fixed frame length per session, a multiple of 4 bytes, at most 256 bytes (to
  confirm).
- CRC-16/CCITT-FALSE from `protocol/crc.hpp` over the whole frame.
- No data-ready line. A slave that is not ready produces a CRC or sequence
  miss, counted as a lost cycle.
- **ESP32-S3 slave:** its next transaction must be queued before the master
  clocks; the re-arm time after each exchange is to be measured.
- **F411 slave:** double-buffered replies (the buffer in flight is never
  written), and the SPI and its DMA are reset on every NSS edge so a clock
  glitch can't shift the frame.
- On the F411, use **SPI2 (PB12–15)**: SPI1 (PA4–7) collides with TIM2 and TIM3
  pins, and TIM5's channels exist only on PA0/PA1 (from the datasheet AF
  tables, to verify).

### 5.7 Bandwidth

Example load: 8 encoder motors, 4 servos, 8 GPIO, 4 ADC.

| | Raw I/O | Closed loop on the aux |
|---|---|---|
| Per cycle | ~32 B down + ~49 B up, plus the mailbox slot | ~45 B down + ~80 B up |
| Cycle rate | the control loop (1 kHz) | the command rate (100–200 Hz) |
| Load | ~650 kbit/s | ~100–200 kbit/s |

Time per 1 kHz raw-I/O cycle (aim ≤ ~40% of 1000 µs):

| Bus | Time | Fits |
|---|---|---|
| SPI 10 MHz | ~80–95 µs with mailbox and driver overhead | yes, even 2 kHz with 30+ channels |
| UART/RS485 3 Mbaud | ~270–330 µs | yes, one node per line |
| CAN FD 1/5 Mbit | ~230 µs | yes |
| Classic CAN 1 Mbit | ~1.4 ms | no: about 3–4 encoder motors per bus |

## 6. Safety

### 6.1 Aux-side

- **Watchdog:** no valid command frame for `timeout_ms` puts every channel in
  its safe state: motors PWM low (and the driver enable dropped), servos their
  fallback pulse. Frames run every tick, armed or not, so this watches the link
  and DriveLink's loop, separately from DriveLink's 200 ms command watchdog.
- **Timeout and loop rate:** loops run at 1–2000 Hz and new loops default to
  100 Hz. The node requires `timeout_ms` ≥ 3 loop periods + 5 ms (the same
  margin as DriveLink's stall detection) at start and when the loop's rate
  changes, which can happen only while disarmed (`rate_hz` is
  `locked_while_armed`). Below that, `TimeoutTooShort` blocks ARM. The default
  20 ms suits loops of 200 Hz and faster.
- **Motor reversal (new safety rule):** on any sign change the aux writes zero,
  waits at least one PWM period, then changes DIR and applies the new duty,
  whatever frames arrive. DriveLink's shared logic keeps its own zero tick, but
  a lost frame or tick jitter could otherwise skip it. The aux HAL otherwise
  keeps `motor_hal`'s contract (DIR is written only with a nonzero compare
  value).
- **Unconfigured:** after reset and before CONFIGURE every output is off or
  high-Z. **Only DriveLink can re-arm**: the aux releases a motor only on a
  frame with the current arm generation and a clear force bit.

### 6.2 Hardware

- The aux drives its motor drivers' enable pin and drops it on watchdog,
  disarm or fault. A board-level e-stop chain cuts the driver enable in
  hardware and covers a hung aux.
- **Board pulls.** While DriveLink itself reboots, its NRST and BOOT0 lines
  float: BOOT0 needs a pull-down and NRST a defined level, or a DriveLink reset
  could start the aux's ROM bootloader. On the F411, BOOT1/PB2 must be low at
  reset. Every aux output pin needs a pull-down (or a driver default) so high-Z
  means off.
- **Pins that are unsafe at reset.** STM32 JTAG/SWD pins have internal pulls
  during and after reset (PA15, PA13, PB4 up; PA14 down; from RM0383, to
  verify). The pin table marks such pins, and the aux refuses them for outputs.

### 6.3 Link loss (new safety rule)

- **Disarmed:** while the link is not cyclic, `LinkDown` blocks ARM. It clears
  by itself.
- **Armed:** lost cycles past `timeout_ms`, an aux reset, or a reply flag
  (watchdog tripped, unconfigured, epoch mismatch) raise `LinkLost` (`disarms`):
  the whole DriveLink disarms and latches Fault, like a local `DriverFault`.
  The reply flags matter: with MOSI broken and MISO working, the aux trips its
  watchdog while DriveLink still gets valid replies. The aux independently
  reaches its safe states.

## 7. Aux firmware

```
aux_controller/
  common/            pure C++20: session, channels, watchdog, reversal rule, pin-table checks
  targets/
    esp32s3/         ESP-IDF project: SPI slave, MCPWM/PCNT/LEDC HAL
    stm32f411/       CMake + arm-none-eabi, STM32 LL: SPI slave + DMA, TIM HAL
  test/native/       native tests of common/
```

No file or folder may be named `aux` (with or without an extension): AUX is a
reserved device name on Windows, and Git for Windows refuses such paths.

- The link protocol and channel definitions come from `protocol/`. The pure
  part builds natively for tests and vdev.
- Each target has a **pin table** (pins, the peripherals and alternate
  functions each can serve, unsafe reset states) and checks DriveLink's choice
  against it at CONFIGURE. Channels on one timer share its frequency, so the
  aux refuses a `pwm_freq_hz` that differs from the timer's other channels.
- STM32 encoder input filtering maps `glitch_ns` to the timer's input filter as
  closely as the hardware allows.
- The aux stores no configuration.

## 8. Aux firmware updates

- **A new core family (core v13)** for single-image targets: BEGIN (node,
  size, SHA-256), WRITE (offset, bytes), FINISH, ABORT, STATUS. It borrows
  OTA's offset, resume and SHA rules but none of its dual-slot, CONFIRM,
  rollback or IDF image parts. All mutations require disarmed.
- **A background job** on the node does the work, not `core_cfg`: F411 sector
  erases take seconds. The loop hands the SPI device to the job while disarmed
  (one device must not be used from two tasks), cyclic exchange pauses, and
  `LinkDown` blocks ARM until the aux is back.
- DriveLink drives NRST and BOOT0 and talks to the STM32 ROM bootloader. The
  ROM bootloader can't be bricked, so an interrupted flash is retried. Readout
  protection level 2 would disable it: the aux must never set RDP 2.
- On a version mismatch the node blocks ARM (`VersionMismatch`) until the aux
  is updated.
- The ESP32-S3 aux used for bring-up is flashed by hand over its USB.
- **Wire change:** firmware, host library, CLI, agent, GUI, ROS, vdev, the
  Python HIL reference and `docs/protocol/` change together (core v13).
- **To verify:** AN2606 confirms that the F411's ROM bootloader accepts SPI2 on
  PB12–15 (secondary sources say SPI1, SPI2 and SPI3 are supported).

## 9. Closed-loop aux channels (later)

The bus decides how smart a channel must be. Raw I/O needs a cycle at the
control loop rate; a closed-loop channel needs only the command rate, which
fits classic CAN or a shared RS485 line (§5.7). The protocol keeps room for a
**closed-loop motor** channel class: the aux runs the shared `pid` kernel in the
cascade form, and DriveLink exposes it as a controller type with the **same item
names as `controller.cascade_pid`** (`mode`, `vel.*`, `pos.*`, `position`,
`velocity`, `velocity_sp`, ...), so ROS and the Tune page work by name. Its
gains cross the mailbox as live params, and its PID internals are visible only
at the bus rate.

## 10. Testing

| Layer | What | Where |
|---|---|---|
| Native | Codecs (round-trip, exact length, malformed input), fragmentation, session, watchdog, epoch handling, the reversal rule; the refactored local and aux types against fakes and a mock transport; the estimator with skipped samples | `protocol/test/`, `firmware/test/native/`, `aux_controller/test/native/` |
| vdev | The pure aux firmware core behind an in-process transport, so host, CLI, GUI and ROS workflows can use aux instances without hardware | `host/vdev/` |
| HIL | Two ESP32-S3 devkits jumpered over SPI: lost-cycle rates, watchdog trip, servo fallback, reset recovery, link loss while armed, MOSI cut | bench checks in [the hardware checklist](../hardware-checklist.md) |
| HIL later | The same checks on the F411 | deferred until the hardware arrives |

Repo checks: `aux_controller/` needs `tools/validate.py` checks and CI jobs (the
arm-none-eabi toolchain for the F411, ESP-IDF for the S3 target, the native
tests), and `tools/version.py` must cover the aux builds.

## 11. Capacity notes

- **ESP32-S3 aux:** the same peripherals as DriveLink (6 MCPWM operators, 4 PCNT
  units, 8 LEDC channels). Good for link bring-up, not as the long-term
  expander.
- **STM32F411 aux:** encoder mode takes a whole timer. A realistic split is 4
  encoders (TIM2–5), TIM1 for 4 motor PWMs at one shared 20–25 kHz, and TIM9–11
  for 2 more PWMs and 2 servos at 50 Hz: about **4 encoder motors + 2 open-loop
  motors + 2 servos** per aux. Pin conflicts between timers and SPI narrow the
  choice (§5.6). No CAN.
- **Next step up:** an STM32G474 (more timers, HRTIM, FDCAN) as another target,
  with no change to this design.

## 12. Proposed phases

Each phase is one PR, with the checks of the areas it touches.

1. **Link protocol library:** cyclic image, fragment stream and session codecs
   in `protocol/`, with native tests.
2. **Aux firmware, common + ESP32-S3 target:** session, watchdog, safe states,
   reversal rule, pin table, SPI slave, motor/encoder/servo HAL; `aux_controller/` checks
   in `validate.py` and CI.
3. **DriveLink node and aux types:** the core end-of-tick hook; the
   parameterised refactor of `mod_motor` and `mod_servo` with the seam changes;
   the SPI master node; `actuator.aux_pwm_dir`, `feedback.aux_quadrature`,
   `actuator.aux_servo_pwm`; diag codes; the simulated aux in vdev.
4. **Two-devkit HIL:** bench checks and hardware-log entries.
5. **STM32F411 target** and its HIL checks.
6. **Aux updates:** the aux-update family (core v13) and STM32 ROM-bootloader
   flashing.

Later: GPIO and ADC types, the closed-loop motor class, UART/RS485 and CAN
transports.

## 13. Open points

- Type ids and final type and code names.
- Whether the aux-update job streams straight to the bootloader or stages the
  image in DriveLink first (PSRAM, or flash), and how that interacts with a
  pending DriveLink OTA.
- The ESP32-S3 slave's re-arm time and the PCB's maximum SPI clock.
- The maximum frame length and mailbox slot size.
- How the GUI shows aux pin numbers (STM32 port/pin names).
- Brake versus coast for aux motors, if the PCB's drivers support it (the local
  twin has no such param today).
- **Unverified facts:** the F411 ROM bootloader's SPI pins (AN2606); the F411
  JTAG pin pulls at reset (RM0383); the F411 timer and SPI alternate-function
  pins (datasheet); that the ESP32-S3 ROM loader has no SPI-slave mode.
