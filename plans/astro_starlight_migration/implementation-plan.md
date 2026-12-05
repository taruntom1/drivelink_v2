# DriveLink Astro 5 + Starlight Migration — Phase-by-Phase Implementation Plan

See [design.md](design.md) for the complete architecture, token system, diagram specs, and URL mapping. Track execution state in [status.md](status.md).

## Branch, PR & Phase Close-Out Rules

- **Branch naming & target:** Every implementation phase (**Phase A** through **Phase F**) is developed on its own feature branch cut from the latest `origin/guide-overhaul` (named `guide-overhaul-phase-<letter>`, using a hyphen because `refs/heads/guide-overhaul` prevents slash-nested refs) and opened as a **separate PR targeting `guide-overhaul`** (never `main`) in order after the previous phase merges.
- **Promotion:** Once all phases (A–F) are merged and verified on `guide-overhaul`, a final promotion PR merges `guide-overhaul` into `main`.
- **Mandatory close-out at the end of every phase:**
  1. Run and pass all exit criteria and validation checks for the phase.
  2. Push the phase branch to `origin` and create the PR targeting `guide-overhaul` (via `gh pr create --base guide-overhaul ...`).
  3. Record the PR number, link, and verification summary in [status.md](status.md) (setting the phase state to `in review`), commit, and push that update to the PR branch.
  4. Provide a ready-to-paste **handoff prompt** for the next phase in the final response. Do not start the following phase until the current PR is reviewed and merged into `guide-overhaul`.

---

## Phase A: Foundation, Theme Tokens, Brand Assets & Data Pipeline

**Goal:** Stand up the Astro 5 + Starlight project skeleton in `guide/`, wire Figma GUI tokens, define the full `--dg-*` diagram CSS token system, create brand SVGs, and implement `tools/guide.py prepare`.

### Tasks
1. **Scaffold Astro 5 + Starlight config in `guide/`:**
   - Create `guide/package.json` (`astro: ^5.6.0`, `@astrojs/starlight: ^0.34.0`, `typescript: ^5.7.0`, scripts: `dev`, `build`, `preview`, `check`).
   - Create `guide/tsconfig.json` (extending `astro/tsconfigs/strict`).
   - Create `guide/src/content.config.ts` using `docsLoader()` and `docsSchema()`.
   - Create `guide/astro.config.mjs` with `site: 'https://taruntom1.github.io'`, `base: '/drivelink_v2'`, logo, favicon, GitHub social link, edit link, `customCss`, and the explicit 7-section sidebar covering all 45 non-index slugs.
   - Create `guide/public/.nojekyll`.
2. **Sync Qt GUI tokens & author `custom.css`:**
   - Update `CSS_OUTPUT` in `host/gui/theme/gen_theme.py` to `guide/src/styles/gui-tokens.css` and run `python host/gui/theme/gen_theme.py`.
   - Create `guide/src/styles/custom.css`:
     - DriveLink Blue Starlight overrides (`:root` dark and `:root[data-theme='light']`).
     - Complete `--dg-*` token system (chrome + `cyan`, `emerald`, `violet`, `amber`, `rose`, `slate` with `-bg`, `-stroke`, `-text` for both dark and light modes).
     - Styling for `.dl-diagram*`, `.dl-photo-slot*`, `.dl-screenshot*`, `.dl-flasher*`, and print/table polish.
3. **Author brand SVGs:**
   - `guide/public/favicon.svg`
   - `guide/src/assets/drivelink-logo.svg`
   - `guide/src/assets/drivelink-hero.svg` (splash technical illustration)
4. **Update `tools/guide.py` (`prepare` stage):**
   - Implement `prepare` to read `VERSION`, `packaging/apt/FINGERPRINT`, `guide/screenshots.json`, and `protocol/defs/*.yaml` (via `tools/gen/model.py`) and emit `guide/src/data/generated.json`.
   - Sync `guide/vendor/esp-web-tools/*.js` → `guide/public/esp-web-tools/` and third-party license notices → `guide/public/third-party/index.html`.
   - Support optional `--firmware` (validating `flash_args.json` + staging `guide/public/flash/`) and `--screenshots` (validating 14 light/dark 1920×1080 PNGs + staging `guide/public/images/screenshots/`).
5. **Update `.gitignore`:**
   - Ignore `guide/node_modules/`, `guide/dist/`, `guide/.astro/`, `guide/public/flash/`, `guide/public/images/screenshots/`, `guide/public/esp-web-tools/`, `guide/public/third-party/`.

### Exit Criteria
- `python host/gui/theme/gen_theme.py --check` passes.
- `python tools/guide.py prepare` generates valid `guide/src/data/generated.json` with all 10 module types, Result/Detail/Diagnostic tables, release URLs, and apt fingerprint.

---

## Phase B: Reusable Astro Components

**Goal:** Build the 5 shared Astro components that power hardware placeholders, CI screenshots, browser flashing, and generated protocol tables.

### Tasks
1. `guide/src/components/PhotoSlot.astro` — Props: `title`, `filename`, `description`. Styled `.dl-photo-slot` card displaying target path `public/images/<filename>` (and rendering the image automatically once a real photo is added at `guide/public/images/<filename>`).
2. `guide/src/components/GuiScreenshot.astro` — Props: `scenario`. Reads `generated.json`; renders theme-reactive light/dark `<img>` pair when staged, or styled placeholder card with scenario caption when building locally without CI screenshots.
3. `guide/src/components/WebFlasher.astro` — Reads `generated.json`; renders `<esp-web-install-button>` pointed at `/drivelink_v2/flash/manifest.json` using local `/drivelink_v2/esp-web-tools/install-button.js` when firmware is staged, or a clean fallback card linking to `#flash-with-esptool`.
4. `guide/src/components/ProtocolModules.astro` — Renders generated module reference sections from `generated.json` (type ID, realtime constraint, parameter/signal/input/action/enum tables).
5. `guide/src/components/ProtocolCodes.astro` — Renders generated Request Result, Request Detail, and Diagnostic Code tables (with `severity`, `kind`, `clears`, `blocks_arm`, `disarms` flags).

### Exit Criteria
- All 5 components type-check cleanly and render valid semantic HTML with accessible `alt`/ARIA attributes.

---

## Phase C: Hand-Authored Theme-Aware Inline SVG Diagrams (10 Components)

**Goal:** Author all 10 reusable SVG diagram components under `guide/src/components/diagrams/` with strict `<defs>` ID prefix isolation, zero hardcoded theme colors, dot-grid canvases, crisp orthogonal connectors, and legends.

### Tasks
Build and verify coordinate geometry (no text clipping, no wire-over-text collisions, balanced margins) for each component:

1. **Topology & Architecture Diagrams:**
   - `SystemPathsDiagram.astro` (prefix `paths-`) — PC Bench / Pi Robot / ROS 2 Robot topologies
   - `LoopArchitectureDiagram.astro` (prefix `loop-`) — Dual-core ESP32-S3 loops (Core 1 `control` 1 kHz + Core 0 `sensor` 100 Hz) + Safety Monitor
   - `SafetyStateDiagram.astro` (prefix `safe-`) — `Disarmed` / `Armed` / `Fault` / `Safe Mode` state machine
   - `WireFrameDiagram.astro` (prefix `wire-`) — Binary frame byte layout + channel classes + `Describe` self-description
   - `AgentLeaseDiagram.astro` (prefix `lease-`) — `drivelink-agent` TCP 47620 + mDNS + lease holder vs observers + preemption
   - `Ros2ControlDiagram.astro` (prefix `ros-`) — ROS 2 controllers + `DriveLinkSystem` + `drivelink_diagnostics` + agent
   - `OtaLifecycleDiagram.astro` (prefix `ota-`) — Dual-slot `ota_0`/`ota_1` update, `pending_confirm`, `OTA CONFIRM` / rollback
2. **Hardware Wiring Diagrams:**
   - `BenchWiringDiagram.astro` (prefix `bw-`) — ESP32-S3 GPIO 4/5/6/7 (ch2 10/11/12/13) ↔ Pololu G2 18v17 ↔ 12 V supply + motor/encoder
   - `ImuWiringDiagram.astro` (prefix `imu-`) — ESP32-S3 GPIO 8/9 (`SDA`/`SCL`) + `3V3`/`GND` ↔ Adafruit BNO055 (`0x28`)
   - `PiUartWiringDiagram.astro` (prefix `piu-`) — Raspberry Pi 5 Pin 8/10/6 (`uart0-pi5`) crossed ↔ ESP32-S3 GPIO 44/43/GND + bridge TX isolation warning

### Exit Criteria
- Every `<marker>`, `<pattern>`, and `<linearGradient>` ID across all 10 components uses its unique prefix.
- Zero hex/rgb hardcoded colors inside diagram geometry/text (all colors bound to `var(--dg-*)`).

---

## Phase D: Content Migration & New Deep-Dive Pages (46 `.mdx` Pages)

**Goal:** Migrate all 43 existing pages verbatim in URL structure and technical fidelity using Starlight MDX components, and author the 3 new pages (`concepts/protocol`, `reference/cli`, `reference/vdev`) verified against the codebase.

### Sub-batches (keeps authoring organized and easy to audit)
1. **Batch D1 — Splash Home & Get DriveLink (5 pages):**
   - `index.mdx` (`template: splash`, hero SVG + 3 CTAs, path `LinkCard`s, subsystem table, quick-start `Aside`)
   - `start.mdx`, `downloads.mdx`, `apt.mdx`, `flash.mdx`
2. **Batch D2 — Concepts (10 pages):**
   - `concepts/firmware.mdx`, `concepts/modules.mdx`, `concepts/control.mdx`, `concepts/imu.mdx`, `concepts/safety.mdx`, `concepts/saving.mdx`, `concepts/agent.mdx`, `concepts/ros.mdx`, `concepts/glossary.mdx`
   - **New:** `concepts/protocol.mdx` (framing, CRC-8/CRC-16, core v10 families, self-description & descriptor hash, time sync v1, agent v3, diag v3)
3. **Batch D3 — PC Bench Walkthrough (9 pages):**
   - `pc/install.mdx`, `pc/connect.mdx`, `pc/wire.mdx`, `pc/layout.mdx`, `pc/first-spin.mdx`, `pc/monitor.mdx`, `pc/tune.mdx`, `pc/imu.mdx`, `pc/update.mdx`
   - Includes all 12+ safety/warning `<Aside>` callouts, `<Steps>`, `<Tabs>`, `BenchWiringDiagram`, `ImuWiringDiagram`, `OtaLifecycleDiagram`, 10 `<GuiScreenshot>` embeds, and 3 hardware `<PhotoSlot>`s.
4. **Batch D4 — Pi Robot & ROS 2 Robot Walkthroughs (11 pages):**
   - `pi/prepare.mdx`, `pi/wire.mdx`, `pi/agent.mdx`, `pi/connect.mdx`, `pi/control.mdx`, `pi/maintenance.mdx`
   - `ros/install.mdx`, `ros/example.mdx`, `ros/drive.mdx`, `ros/robot.mdx`, `ros/recover.mdx`
   - Includes `PiUartWiringDiagram`, `AgentLeaseDiagram`, `Ros2ControlDiagram`, 4 remote `<GuiScreenshot>` embeds, 2 hardware `<PhotoSlot>`s, and Lyrical/Jazzy `<Tabs>`.
5. **Batch D5 — Reference & Support (11 pages):**
   - `reference/bench.mdx`, `reference/modules.mdx`, `reference/codes.mdx`, `reference/gui.mdx`, `reference/agent.mdx`, `reference/ros.mdx`, `reference/packages.mdx`
   - **New:** `reference/cli.mdx` (all `drivelink-cli` subcommand groups, global options, JSON/NDJSON mode, exit codes, examples)
   - **New:** `reference/vdev.mdx` (all `drivelink-vdev` flags, TCP/PTY usage, persistent state, scenario-file fault/stall injection, using with GUI/agent/ROS 2)
   - `troubleshooting.mdx`, `about.mdx`

### Exit Criteria
- Every one of the 43 original slugs exists with no lost steps, commands, pin tables, or safety callouts.
- All internal links use `/drivelink_v2/.../` trailing-slash format.

---

## Phase E: Legacy Cleanup, Validation Tooling & Hybrid CI/CD

**Goal:** Remove obsolete Python static renderer files, finish `tools/guide.py` (`build`, `check`, `combine`), update unit tests and validation hooks, and configure hybrid GitHub Actions deployment.

### Tasks
1. **Remove obsolete legacy files:**
   - Delete `guide/navigation.json`, `guide/requirements.txt`, `guide/templates/page.html`, `guide/pages/**`, `guide/assets/drive-link-paths.svg`, `guide/assets/site.css`, `guide/assets/site.js`, `guide/assets/theme.css`.
2. **Finish `tools/guide.py` & `guide/tests/test_build.py`:**
   - Implement `build` (prepare → `npm run build` → stage → check), `check` (links, anchors, Pagefind index, alt text, duplicate IDs / SVG `<defs>` uniqueness, external asset check, apt path collision check), and `combine` (apt snapshot SHA-256 preservation).
   - Update `guide/tests/test_build.py` to test `prepare`, generated protocol JSON, release URL tilde normalization, firmware manifest staging, strict release validation, HTML/link/SVG-ID checking, and apt `combine` preservation.
3. **Update repository tooling & docs:**
   - Update `tools/validate.py` (`plan_guide`) to run `guide/tests/test_build.py` + `tools/guide.py build` + `tools/guide.py check` (gracefully reporting `Unavailable` if `node`/`npm` is missing locally).
   - Update `tools/setup_linux.sh` (`guide` profile) and `guide/CLAUDE.md` with Astro 5 + Starlight authoring & build instructions.
   - Update `README.md`, `docs/development.md` (guide build section), and `packaging/apt/README.md` (hybrid Pages deploy note).
4. **Configure Hybrid CI/CD:**
   - Create `.github/workflows/docs.yml` (push to `main`, PR on docs paths, `workflow_dispatch`): Node 22 + npm cache (`guide/package-lock.json`), `tools/guide.py prepare`, `npm ci`, `npm run build`, `tools/guide.py check`, preserve `dists/` + `pool/` + `drivelink-archive-keyring.asc` from `gh-pages` via `tools/guide.py combine`, `actions/upload-pages-artifact@v3`, and `actions/deploy-pages@v4`.
   - Update `.github/workflows/ci.yml` (`guide-preview` and `apt-publish` jobs) to use Node 22 + `npm ci` + `tools/guide.py build` + `combine` with CI screenshots, packaged firmware, and freshly signed apt tree.

### Exit Criteria
- `python -m unittest discover -s guide/tests` passes.
- `python tools/validate.py --only gen` passes (including `gen_theme.py --check` and `tools/tests`).

---

## Phase F: Build, Link Audit, Visual Inspection & Handoff

**Goal:** Verify the production Astro build, audit all links/slugs/SVG IDs, visually inspect rendered pages and all 10 SVG diagrams in both dark and light modes, and summarize the migration.

### Tasks
1. **Install & Build (Node 22 via local Node or `node:22-alpine` Docker container):**
   - Run `npm install` to generate `guide/package-lock.json`, then run `npm ci && npm run build` and verify zero errors/warnings.
2. **Automated Integrity Audit:**
   - Run `python tools/guide.py check --site guide/dist` to verify every internal link, anchor, base prefix, Pagefind search index, alt attribute, and unique SVG `<defs>` ID.
   - Run `python -m unittest discover -s guide/tests` and `python host/gui/theme/gen_theme.py --check`.
3. **Browser Visual Inspection (Dark + Light Modes):**
   - Serve `guide/dist` locally (via `astro preview` / Python mounted server on `/drivelink_v2/`) and inspect key pages and every single SVG diagram component in both **dark** and **light** themes (desktop & narrow widths) using the browser subagent to verify:
     - Zero text overflow or clipping inside diagram cards
     - Zero connectors crossing text
     - Strong legibility and contrast in both dark and light modes
     - Splash hero, `PhotoSlot`, `GuiScreenshot` fallback, `WebFlasher` fallback, and generated `ProtocolModules`/`ProtocolCodes` tables render cleanly.
4. **Update Status & Report Summary:**
   - Update `plans/astro_starlight_migration/status.md` with completed phases and verification evidence.
   - Present final summary: changed files, page/diagram inventory, `PhotoSlot` filenames awaiting real images, and GitHub repository Settings → Pages reminders.
