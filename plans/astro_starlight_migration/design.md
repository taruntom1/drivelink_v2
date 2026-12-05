# DriveLink Documentation Migration to Astro 5 + Starlight — Design

This document specifies the architecture, visual system, diagram catalog, information architecture, and CI/CD publishing design for migrating DriveLink's existing custom Python static guide (`guide/` + `tools/guide.py`) to **Astro 5 + Starlight** with hand-authored, theme-aware inline SVG diagrams.

All technical facts in this design are grounded in the current `drivelink_v2` codebase (`VERSION` `0.1.1`).

---

## 1. Settled Decisions

| Topic | Decision | Rationale |
|---|---|---|
| **Site location** | Replace `guide/` in place with the Astro 5 + Starlight project. Keep developer/wire specs in `docs/`. | Preserves repo layout conventions, `guide/CLAUDE.md`, `guide/screenshots.json`, and `guide/vendor/esp-web-tools/`, while removing the obsolete Python renderer in the same migration. |
| **Deployment & `apt` co-existence** | **Hybrid CI**: update `.github/workflows/ci.yml` for tag/release combined builds AND add a safe `.github/workflows/docs.yml` on `main` that preserves `dists/`, `pool/`, and `drivelink-archive-keyring.asc` from `gh-pages`. | `https://taruntom1.github.io/drivelink_v2/` serves **both** the guide and the signed Ubuntu `apt` repository. Preserving apt files on `main` doc updates allows fast doc iteration without breaking `apt update`. |
| **Dynamic & CI features** | Preserve all three natively in Astro: local `<WebFlasher>` (`esp-web-tools`), CI light/dark `<GuiScreenshot>` (with local placeholder fallback) + hardware `<PhotoSlot>`, and YAML-generated protocol/version/apt data (`guide/src/data/generated.json`). | Zero feature regression from the existing guide; protocol tables, firmware flasher, and automated Qt GUI screenshots stay single-source-of-truth. |
| **Brand palette** | **DriveLink Blue** (`#2a64c9` light / `#3b7be8` dark / `#8ab4ff` dark text) synced with `host/gui/theme/tokens.json` via `gen_theme.py`, paired with a 6-family `--dg-*` SVG diagram token palette. | Unifies the documentation site visually with the Qt desktop app while giving diagrams crisp dark/light semantic hierarchy. |
| **Content scope & URLs** | **Expanded Full Guide (46 pages)**: preserve all **43 existing URL slugs** verbatim + add **3 new deep-dive pages** (`concepts/protocol`, `reference/cli`, `reference/vdev`). | Zero broken links from `packaging/apt/README.md`, `docs/pi-setup.md`, `README.md`, or user bookmarks, while bringing CLI, virtual device, and wire protocol documentation into the guide. |
| **Branch & PR workflow** | **One PR per phase targeting `guide-overhaul`** (Phases A → F merge sequentially into `guide-overhaul`, which merges to `main` after Phase F verification). | Keeps every PR reviewable, isolated, and easy to verify incrementally without disrupting `main` mid-migration. |

---

## 2. Stack & Configuration

### Core Dependencies (`guide/package.json`)
- `astro`: `^5.6.0`
- `@astrojs/starlight`: `^0.34.0`
- `typescript`: `^5.7.0`
- **Zero external diagram libraries** (no Mermaid, PlantUML, D3, or runtime JS charting libraries). All diagrams are pure static inline SVG Astro components.
- Built-in Pagefind search provided natively by Starlight.

### Content Layer (`guide/src/content.config.ts`)
Uses Astro 5's Content Layer API:
```ts
import { defineCollection } from 'astro:content';
import { docsLoader } from '@astrojs/starlight/loaders';
import { docsSchema } from '@astrojs/starlight/schema';

export const collections = {
  docs: defineCollection({ loader: docsLoader(), schema: docsSchema() }),
};
```

### Astro & Starlight Config (`guide/astro.config.mjs`)
- `site`: `'https://taruntom1.github.io'`
- `base`: `'/drivelink_v2'`
- `title`: `'DriveLink'`
- `description`: `'ESP32-S3 motion control stack — self-describing firmware, desktop app, Linux agent, CLI, and ROS 2 integration.'`
- `logo`: `{ src: './src/assets/drivelink-logo.svg', alt: 'DriveLink' }`
- `favicon`: `'/favicon.svg'`
- `social`: `[{ icon: 'github', label: 'GitHub', href: 'https://github.com/taruntom1/drivelink_v2' }]`
- `editLink`: `{ baseUrl: 'https://github.com/taruntom1/drivelink_v2/edit/main/guide/' }`
- `customCss`: `['./src/styles/gui-tokens.css', './src/styles/custom.css']`
- Explicit multi-section `sidebar` using `{ label, slug }` entries (matching all 45 non-index pages).
- `public/.nojekyll` included so GitHub Pages serves `_astro/` and `pagefind/` cleanly.

### Brand Assets
- `guide/public/favicon.svg`: Geometric DriveLink emblem in cobalt blue (`#2a64c9` / `#3b7be8`) depicting a stylized motion pulse / linked nodes mark.
- `guide/src/assets/drivelink-logo.svg`: Compact header mark matching the favicon.
- `guide/src/assets/drivelink-hero.svg`: Clean technical SVG illustration for the splash page showing an ESP32-S3 motion controller node connected to a closed-loop motor/encoder block, IMU sensor, and live host/ROS 2 telemetry waveforms.

---

## 3. Theme & Diagram Token System

### Synced Qt GUI Tokens (`guide/src/styles/gui-tokens.css`)
- `host/gui/theme/gen_theme.py` updates `CSS_OUTPUT` from `guide/assets/theme.css` to `guide/src/styles/gui-tokens.css`.
- Keeps `python tools/validate.py --only gen` (`gen_theme.py --check` + `test_gen_theme.py`) green with Figma `tokens.json` remaining the single source of truth for GUI colors.

### Starlight Palette & SVG Diagram Tokens (`guide/src/styles/custom.css`)
Defines both dark (`:root`) and light (`:root[data-theme='light']`) tokens:

1. **Starlight Chrome Overrides (`--sl-color-accent-*`, `--sl-color-gray-*`):**
   - Dark mode: cobalt accent (`--sl-color-accent-low: #132a4f`, `--sl-color-accent: #3b7be8`, `--sl-color-accent-high: #9bc0ff`), slate-ink surfaces aligned with GUI `#0b0d10` / `#111418` / `#171b20`.
   - Light mode: cobalt accent (`--sl-color-accent-low: #dce8fd`, `--sl-color-accent: #2a64c9`, `--sl-color-accent-high: #173d82`), crisp neutral grays aligned with GUI `#f4f6f8` / `#ffffff`.

2. **Theme-Aware SVG Diagram Tokens (`--dg-*`):**
   - **Surface & chrome:** `--dg-canvas`, `--dg-grid`, `--dg-border`, `--dg-text`, `--dg-muted`, `--dg-wire`, `--dg-pill-bg`, `--dg-pill-border`, `--dg-pill-text`.
   - **Six semantic families** (`cyan`, `emerald`, `violet`, `amber`, `rose`, `slate`), each providing `-bg`, `-stroke`, and `-text` calibrated for WCAG AA+ contrast in both dark and light modes:
     - `cyan`: Primary data / host / transport / protocol paths
     - `emerald`: Verified / armed-ok / sensor feedback / confirmed states
     - `violet`: Configuration / loops / ROS 2 / controller / software orchestration
     - `amber`: Power / actuators / caution / watchdog / pending states
     - `rose`: Safety stops / faults / disarm fast-path / contention warnings
     - `slate`: Hardware enclosures / neutral buses / secondary metadata

3. **Reusable Component Styles:**
   - Diagram wrapper: `.dl-diagram`, `.dl-diagram svg`, `.dl-diagram .dg-mono`, `.dl-diagram__caption`, `.dl-diagram__legend`, `.dl-diagram__dot`.
   - Photo/screenshot placeholder card: `.dl-photo-slot`, `.dl-photo-slot__header`, `.dl-photo-slot__badge`, `.dl-photo-slot__title`, `.dl-photo-slot__desc`, `.dl-photo-slot__path`.
   - GUI screenshot wrapper: `.dl-screenshot` (switches light/dark `<img>` automatically based on `:root[data-theme='light']` vs dark, with zero JS required).
   - Web flasher card: `.dl-flasher` (clean bordered control box around `<esp-web-install-button>`).

---

## 4. Reusable Astro Components (`guide/src/components/`)

| Component | Props | Behavior |
|---|---|---|
| `PhotoSlot.astro` | `title`, `filename`, `description` | Renders a styled placeholder card pointing to `guide/public/images/<filename>` for physical hardware, wiring, and robot bench photos. If the file exists at build time in `public/images/<filename>`, can render the actual `<img>` with caption (or clean placeholder when absent). |
| `GuiScreenshot.astro` | `scenario` | Looks up `scenario` (one of the 14 entries in `guide/screenshots.json`) in `generated.json`. When CI-rendered `light` & `dark` 1920×1080 PNGs are staged in `public/images/screenshots/`, renders both images with CSS theme switching (`[data-theme='light']` / dark) and descriptive alt text + `<figcaption>`. Locally (when screenshots aren't staged), renders a clean `.dl-photo-slot` placeholder with the scenario caption and CI note. |
| `WebFlasher.astro` | *(reads `generated.json`)* | When release/CI firmware (`drivelink-merged.bin` + `flash/manifest.json`) is staged in `public/flash/`, renders the local `<script type="module" src="/drivelink_v2/esp-web-tools/install-button.js">` and `<esp-web-install-button manifest="/drivelink_v2/flash/manifest.json">`. When built locally without firmware, shows a crisp callout pointing directly to the `#flash-with-esptool` fallback section. |
| `ProtocolModules.astro` | *(reads `generated.json`)* | Renders structured sections & tables for all module types emitted from `protocol/defs/*.yaml` (parameters, ranges, flags, signals, inputs, actions, enums). |
| `ProtocolCodes.astro` | `section?: 'result' \| 'detail' \| 'diag' \| 'all'` | Renders generated Request Result, Request Detail, and Diagnostic Code tables from `protocol/defs/registry.yaml` and `protocol/defs/diag_codes.yaml`. |

### Data Generation (`tools/guide.py prepare` → `guide/src/data/generated.json`)
Generated automatically from repository sources so zero version numbers, fingerprints, or protocol tables are hand-duplicated:
- `version`: from `VERSION` (`0.1.1`)
- `releaseMode`: boolean (`--release`)
- `projectUrl`: `https://github.com/taruntom1/drivelink_v2`
- `basePath`: `/drivelink_v2`
- `aptUrl`: configurable (`https://taruntom1.github.io/drivelink_v2` in release; localhost allowed in preview)
- `fingerprint`: formatted 40-hex fingerprint from `packaging/apt/FINGERPRINT` (or `--fingerprint` in preview)
- `fingerprintIsOfficial`: boolean
- `assets`: release download URLs (preserving GitHub Release's `~` → `.` normalization for `.deb` filenames)
- `esptool`: exact command flags derived from `flash_args.json` (defaults: `--flash_mode dio --flash_size 16MB --flash_freq 80m`, `0x0 drivelink-merged.bin`)
- `flasherAvailable`: boolean + firmware version metadata when `--firmware` is passed
- `screenshots`: map of all 14 `screenshots.json` entries with `alt`, `caption`, and `available` flag when `--screenshots` is passed
- `protocol`: structured JSON extracted via `tools/gen/model.py` (`types`, `results`, `details`, `diagnostics`, `descriptor_hash`)

---

## 5. Hand-Authored Inline SVG Diagram Catalog (`guide/src/components/diagrams/`)

### Strict Authoring Standards
- Every diagram is a standalone `.astro` component wrapped in `<figure class="dl-diagram not-content">`.
- `<svg viewBox="0 0 W H" role="img" aria-label="...">` with `W = 760` or `780`, responsive via CSS `width: 100%; height: auto`.
- **Unique `<defs>` ID prefix per component** (e.g., `paths-dots`, `paths-arrow`, `bw-dots`, `bw-arrow`) — verified automatically by `tools/guide.py check`.
- **Zero hardcoded theme colors** inside SVG geometry/text: all fills, strokes, and text reference `var(--dg-*)`.
- Consistent technical aesthetic: dot-grid rounded canvas (`rx="10"`), uppercase muted column/layer headers (`10.5px`, `700`, `0.08em`), rounded cards (`rx="10"`–`12`), orthogonal connectors with `Q` rounded bends, arrowheads, dashed lines for secondary/observer/bypass paths, monospace bus pills (`class="dg-mono"`), and `<figcaption class="dl-diagram__caption">` with concise takeaway + color-dot legend.

### 10 Planned Diagrams
1. **`SystemPathsDiagram.astro`** (`paths-`, `780×360`) — Used in `start.mdx`. Replaces `drive-link-paths.svg`. Three clean horizontal/tiered topology lanes:
   - **PC Bench**: `drivelink-gui` / `drivelink-cli` ↔ `USB-UART 921,600 baud` ↔ `ESP32-S3`
   - **Pi Robot**: `drivelink-gui (PC)` ↔ `LAN TCP :47620 + mDNS` ↔ `drivelink-agent (Pi 5)` ↔ `3.3 V UART0` ↔ `ESP32-S3`
   - **ROS 2 Robot**: `ros2_control (DriveLinkSystem)` + `drivelink_diagnostics` ↔ `Local TCP :47620` ↔ `drivelink-agent` ↔ `ESP32-S3`
2. **`LoopArchitectureDiagram.astro`** (`loop-`, `780×380`) — Used in `concepts/modules.mdx` & `concepts/control.mdx`. Dual-core ESP32-S3 runtime model:
   - **Core 1 — `control` RT Loop (1000 Hz, prio 20)**: `feedback.quadrature` (PCNT 4×) → `controller.cascade_pid` (Pos → Vel → Duty) → `actuator.pwm_dir` (25 kHz MCPWM)
   - **Core 0 — `sensor` Non-RT Loop (100 Hz, prio 10)**: `imu.bno055` (I²C 400 kHz) → cross-loop lock-free source link (`.value` + `.age_us`)
   - **Supervision & I/O**: Independent `10 ms Safety Monitor (esp_timer)` + `UART0 RX/TX tasks` + `NVS A/B Store`
3. **`SafetyStateDiagram.astro`** (`safe-`, `780×340`) — Used in `concepts/safety.mdx` & `troubleshooting.mdx`. State machine:
   - `Disarmed` → `ARM` (preconditions box: valid layout, ≥1 cmd group, no fault/reboot/OTA/safe-mode) → `Armed`
   - `Armed` → `Disarmed`: fast `DISARM (0x03)` (RX task) OR `WatchdogTimeout` (200 ms default, unlatched)
   - `Armed` / `Disarmed` → `Fault` (latched): `LoopStalled` (>3 periods + 5 ms) / `DriverFault` / `ReadFailed`; cleared only via `ACK_FAULT` when disarmed & condition clear
   - Separate crash escalation block: `3× crash reset (<30 s)` → `Safe Mode` (0 loops running, config/OTA open) → `EXIT_SAFE_MODE`
4. **`WireFrameDiagram.astro`** (`wire-`, `780×360`) — Used in `concepts/protocol.mdx`. Two stacked bands:
   - **Binary Frame Layout**: `0xAA 0xAA 0xAA` (3 B preamble) | `MSG_TYPE` (1 B) | `LEN` (2 B LE) | `HCRC` (1 B CRC-8/SMBUS over TYPE+LEN) | `Payload` (0..1024 B, v10 core / v3 diag / v1 time / v3 agent) | `CRC16` (2 B CCITT-FALSE)
   - **Channel Map & Self-Description**: `0x01–0x3F` Commands, `0x40–0x7F` Responses, `0x80` Status, `0x81–0x9F` Sub Groups, `0xA0–0xBF` Cmd Groups, `0xC0–0xFE` Events + `GET_INFO (hash 0x7FB5CC36)` → `GET_TYPES / ITEMS / ENUM / CODES`
5. **`AgentLeaseDiagram.astro`** (`lease-`, `780×350`) — Used in `concepts/agent.mdx` & `pi/control.mdx`. Shows `drivelink-agent` (`TCP :47620`, `_drivelink._tcp.local.`, `/etc/drivelink/token`) mediating:
   - 1 **Lease Holder** (`ROS 2` or `GUI`): exclusive `ARM`, `CMD_CONFIG`, `0xA0–0xBF` command frames
   - Multiple **Observers** (`GUI Monitor`, `drivelink_diagnostics`, `drivelink-cli`): live telemetry + universal fast `DISARM (0x03)`
   - **Preemption Sequence**: `LeaseTake` → `DISARM` → `CMD_CLEAR` → transfer lease
6. **`Ros2ControlDiagram.astro`** (`ros-`, `780×370`) — Used in `concepts/ros.mdx` & `ros/example.mdx`. Shows:
   - Teleop / Nav2 (`/cmd_vel` `TwistStamped`, 0.25 s timeout) → `diff_drive_controller` (`/odom`), `joint_state_broadcaster` (`/joint_states`), `imu_sensor_broadcaster` (`/imu`)
   - `controller_manager` (100 Hz) → `drivelink_hardware/DriveLinkSystem` (lease holder, `client_kind=Ros`)
   - Parallel `drivelink_diagnostics` observer (`/diagnostics` 5 Hz, `~/ack_fault`, `~/recover`)
   - Local TCP `:47620` → `drivelink-agent` → ESP32-S3 (1000 Hz `control` + 100 Hz `sensor`)
7. **`BenchWiringDiagram.astro`** (`bw-`, `780×380`) — Used in `pc/wire.mdx`. Clean hardware schematic:
   - `ESP32-S3-DevKitC-1` (`GPIO 4` PWM, `GPIO 5` DIR, `GPIO 6` Enc A, `GPIO 7` Enc B; callout for Ch 2 `GPIO 10/11/12/13`)
   - `Pololu G2 18v17 (md31c)` (`PWM`, `DIR`, `SLP` default on, `VIN`, `GND`, `OUTA`/`OUTB`, `3V3` NC)
   - `Fused & Switched 12 V Supply` (+ bulk cap polarity note)
   - `12 V Gear Motor + Quadrature Encoder` (power pair separate from 3.3 V logic A/B + level-shift note + shared signal GND rail)
8. **`ImuWiringDiagram.astro`** (`imu-`, `760×250`) — Used in `pc/wire.mdx` & `pc/imu.mdx`.
   - `ESP32-S3-DevKitC-1` (`GPIO 8` SDA, `GPIO 9` SCL, `3V3`, `GND`) ↔ `Adafruit BNO055 Breakout` (`SDA`, `SCL`, `VIN`, `GND`, default `0x28`, 400 kHz I²C, non-RT sensor loop)
9. **`PiUartWiringDiagram.astro`** (`piu-`, `760×280`) — Used in `pi/wire.mdx`.
   - `Raspberry Pi 5 (40-pin Header, dtoverlay=uart0-pi5, /dev/ttyAMA0)`: `Pin 8 / GPIO 14 (TX)`, `Pin 10 / GPIO 15 (RX)`, `Pin 6 (GND)` crossed to `ESP32-S3-DevKitC-1`: `GPIO 44 (RX)`, `GPIO 43 (TX)`, `GND` at 3.3 V / 921,600 baud 8N1
   - Distinct rose callout badge: isolate on-board USB-UART bridge TX from GPIO 44 (or connect via USB bridge instead)
10. **`OtaLifecycleDiagram.astro`** (`ota-`, `780×310`) — Used in `pc/update.mdx`.
    - 16 MB Flash map (`ota_0` 4 MiB Active ↔ `ota_1` 4 MiB Staging, `nvs` preserved)
    - State flow: `OTA BEGIN` → `WRITE (≤512 B)` → `FINISH (SHA-256 + IDF header)` → `REBOOT` → `pending_confirm (ARM blocked)` → host verifies `running_elf_sha256` → `OTA CONFIRM` (happy path) OR reset/crash → automatic bootloader rollback (dashed rose path)

### Hardware `PhotoSlot` Inventory (6 slots, `guide/public/images/<filename>`)
1. `bench-esp32-s3-usb.jpg` (`pc/connect.mdx`) — Bare ESP32-S3-DevKitC-1 connected over USB-to-UART
2. `bench-motor-encoder-wiring.jpg` (`pc/wire.mdx`) — Bench wiring: ESP32-S3, Pololu G2 18v17, fused 12 V supply, gear motor & encoder
3. `bench-bno055-imu.jpg` (`pc/imu.mdx`) — Adafruit BNO055 wired to GPIO 8/9 and mounted flat
4. `pi5-esp32-uart-harness.jpg` (`pi/wire.mdx`) — Raspberry Pi 5 header wired to ESP32-S3 UART0
5. `robot-on-stands.jpg` (`ros/example.mdx`) — Two-wheel robot elevated on stands with wheels clear
6. `reference-parts-kit.jpg` (`reference/bench.mdx`) — Reference hardware kit laid out before assembly

---

## 6. Information Architecture (46 Pages)

All **43 existing slugs** are preserved verbatim, plus **3 new pages** (`concepts/protocol`, `reference/cli`, `reference/vdev`):

| Section | Slug | Title | Diagrams / Visuals |
|---|---|---|---|
| *(Splash)* | `index` | DriveLink User Guide | `drivelink-hero.svg`, `GuiScreenshot(connect)`, `GuiScreenshot(device)` |
| **Get DriveLink** | `start` | Start here | `SystemPathsDiagram` |
| | `downloads` | Downloads | Starlight `Tabs` (Windows / Ubuntu) |
| | `apt` | Install from apt | Generated fingerprint & apt URL |
| | `flash` | Flash in the browser | `WebFlasher`, Starlight `Tabs` (Windows / Ubuntu) |
| **Concepts** | `concepts/firmware` | Firmware and serial | — |
| | `concepts/modules` | Modules, instances, and loops | `LoopArchitectureDiagram` |
| | `concepts/control` | Actuators, encoders, and controllers | `LoopArchitectureDiagram` |
| | `concepts/imu` | IMU | — |
| | `concepts/safety` | Arming and faults | `SafetyStateDiagram` |
| | `concepts/saving` | Saving and reverting | — |
| | `concepts/agent` | Agent, leases, and tokens | `AgentLeaseDiagram` |
| | `concepts/ros` | ROS 2 in five minutes | `Ros2ControlDiagram` |
| | `concepts/protocol` *(new)* | Wire protocol and self-description | `WireFrameDiagram` |
| | `concepts/glossary` | Glossary | 32+ terms table |
| **PC Bench** | `pc/install` | Install the app | Starlight `Tabs` (Windows / Ubuntu) |
| | `pc/connect` | Connect and tour | `PhotoSlot(bench-esp32-s3-usb.jpg)` |
| | `pc/wire` | Wire the bench | `BenchWiringDiagram`, `ImuWiringDiagram`, `PhotoSlot(bench-motor-encoder-wiring.jpg)` |
| | `pc/layout` | Build the layout | `GuiScreenshot(layout-add-instance)`, `GuiScreenshot(layout-review)` |
| | `pc/first-spin` | First spin | `GuiScreenshot(monitor-command-disarmed)` |
| | `pc/monitor` | Monitor | `GuiScreenshot(monitor)` |
| | `pc/tune` | Tune and identify | `GuiScreenshot(tune-identify)`, `GuiScreenshot(tune)` |
| | `pc/imu` | Add and calibrate the IMU | `ImuWiringDiagram`, `GuiScreenshot(layout-calibration-applied)`, `PhotoSlot(bench-bno055-imu.jpg)` |
| | `pc/update` | Update firmware | `OtaLifecycleDiagram`, `GuiScreenshot(update-confirmed)` |
| **Pi Robot** | `pi/prepare` | Prepare the Raspberry Pi | — |
| | `pi/wire` | Wire the Pi to the ESP | `PiUartWiringDiagram`, `PhotoSlot(pi5-esp32-uart-harness.jpg)` |
| | `pi/agent` | Install the agent and add the device | — |
| | `pi/connect` | Connect the desktop app over the LAN | `GuiScreenshot(remote-agent-found)`, `GuiScreenshot(remote-agent)` |
| | `pi/control` | Share the device safely | `AgentLeaseDiagram`, `GuiScreenshot(remote-monitor-observer)`, `GuiScreenshot(remote-take-ros)` |
| | `pi/maintenance` | Upgrade or remove the agent | — |
| **ROS 2 Robot** | `ros/install` | Install ROS 2 and DriveLink | Starlight `Tabs` (Lyrical / Jazzy) |
| | `ros/example` | Start the two-wheel example | `Ros2ControlDiagram`, `PhotoSlot(robot-on-stands.jpg)` |
| | `ros/drive` | Drive with the keyboard | — |
| | `ros/robot` | Describe your own robot | — |
| | `ros/recover` | Diagnose and recover the ROS drive | — |
| **Reference** | `reference/bench` | Reference build | `PhotoSlot(reference-parts-kit.jpg)` |
| | `reference/modules` | Module types and parameters | `ProtocolModules` (YAML-generated) |
| | `reference/codes` | Status, fault, and diagnostic codes | `ProtocolCodes` (YAML-generated) |
| | `reference/gui` | Desktop app screens | — |
| | `reference/agent` | Agent configuration, service, and network | — |
| | `reference/ros` | ROS 2 hardware and launch reference | — |
| | `reference/cli` *(new)* | CLI (`drivelink-cli`) | Full command groups, global flags, JSON mode, exit codes |
| | `reference/vdev` *(new)* | Virtual device (`drivelink-vdev`) | Flags, TCP/PTY mode, scenario injection, GUI/ROS testing without hardware |
| | `reference/packages` | Packages, versions, and limits | — |
| **Support** | `troubleshooting` | Troubleshooting and FAQ | `SafetyStateDiagram` |
| | `about` | About DriveLink | Third-party notices link (`/drivelink_v2/third-party/`) |

### Authoring Conventions Preserved from `guide/CLAUDE.md`
- Plain English, second person, short sentences, observable step outcomes.
- Every motor-motion procedure preceded by a `<Aside type="danger" title="Safety">` callout (wheels off ground, current-limited supply, low duty cap, hand on power switch).
- Every settings-erasing or destructive procedure preceded by a `<Aside type="caution" title="Warning">` callout.
- Starlight MDX primitives (`Aside`, `Steps`, `Tabs`, `TabItem`, `Card`, `CardGrid`, `LinkCard`, `Badge`, `FileTree`) used consistently across all pages.
- All internal links include the `/drivelink_v2/` base prefix and trailing slash consistently.

---

## 7. CI/CD, Tooling & Validation Architecture

### `tools/guide.py` Subcommands
1. `prepare` (`[--firmware DIR] [--screenshots DIR] [--release] [--apt-url URL] [--fingerprint HEX]`):
   - Writes `guide/src/data/generated.json` from `VERSION`, `packaging/apt/FINGERPRINT`, and `protocol/defs/*.yaml`.
   - Syncs `guide/vendor/esp-web-tools/*.js` → `guide/public/esp-web-tools/` and third-party license notices → `guide/public/third-party/`.
   - When `--firmware` is supplied, validates `flash_args.json` + `drivelink-merged.bin` and stages `guide/public/flash/{manifest.json,drivelink-merged.bin}`.
   - When `--screenshots` is supplied, validates all 14 light/dark 1920×1080 PNG pairs and stages `guide/public/images/screenshots/<scenario>-{light,dark}.png`.
   - Enforces strict checks under `--release` (requires official apt URL, official fingerprint, firmware package, and all 14 screenshots).
2. `build` (same flags + `--out DIR`, default `build/guide`):
   - Runs `prepare`, invokes `npm run build` in `guide/`, copies `guide/dist/` atomically to `OUT`, and runs `check`.
3. `check` (`--site DIR`, default `guide/dist`):
   - Verifies Pagefind index (`pagefind/pagefind-entry.json`) exists.
   - Audits every built HTML page: all internal links/anchors resolve inside `/drivelink_v2/`, no external asset scripts/styles, `<img>` alt text present, no duplicate element IDs (catches colliding SVG `<defs>` IDs on the same page!), and zero collisions with protected apt paths (`dists`, `pool`, `drivelink-archive-keyring.asc`).
4. `combine` (`--site DIR --apt DIR --out DIR`):
   - Copies the apt tree and overlays the built Astro site, then verifies SHA-256 hashes of every file in `dists/`, `pool/`, and `drivelink-archive-keyring.asc` are bit-for-bit identical, `.nojekyll` exists, and `check` passes.

### Hybrid CI/CD Workflows
1. **`.github/workflows/docs.yml` (New):**
   - Triggers: `push` to `main` (on `guide/**`, `protocol/defs/**`, `tools/guide.py`, `VERSION`, `.github/workflows/docs.yml`), `pull_request` on the same paths, and `workflow_dispatch`.
   - `build` job (`ubuntu-24.04`):
     - `actions/setup-node@v4` with Node 22 + `cache: npm` (`cache-dependency-path: guide/package-lock.json`)
     - Install `python3-yaml` (for `tools/guide.py prepare`)
     - `python3 tools/guide.py prepare`
     - `npm ci` + `npm run build` (working-directory: `guide`)
     - `python3 tools/guide.py check --site guide/dist`
     - On non-PR events: check out `gh-pages` into a temporary directory; if `dists/`, `pool/`, and `drivelink-archive-keyring.asc` exist there, combine them with `guide/dist` via `tools/guide.py combine` and verify with `tools/apt_repo.py verify` so the live apt repo is never wiped; otherwise upload `guide/dist` directly.
     - `actions/upload-pages-artifact@v3` from the verified staging directory.
   - `deploy` job (`needs: build`, `if: github.event_name != 'pull_request'`, `environment: github-pages`, `permissions: { pages: write, id-token: write }`):
     - `actions/deploy-pages@v4`.
2. **`.github/workflows/ci.yml` (Updated):**
   - `guide-preview`: installs Node 22 + `npm ci`, runs `python3 tools/guide.py build --screenshots screenshots --firmware ...` + `combine` with throwaway-key apt tree + `apt_repo.py verify`, uploads `guide-preview` artifact.
   - `apt-publish` (on `v*` tags): installs Node 22 + `npm ci`, runs `python3 tools/guide.py build --release --screenshots screenshots --firmware ...` + `combine` with real signed apt tree + `apt_repo.py verify`, mirrors to `gh-pages`, uploads Pages artifact for `guide-deploy`.

### Local Validation (`tools/validate.py --only guide`)
- Runs `unittest` on `guide/tests/test_build.py`, `tools/guide.py prepare`, Astro `npm run build` (checking `node`/`npm` availability cleanly via `Unavailable` when absent, just like `need_docker()` / `idf_env()`), and `tools/guide.py check`.
