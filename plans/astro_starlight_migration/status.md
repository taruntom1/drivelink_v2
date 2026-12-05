# Astro 5 + Starlight Migration Status

Tracking status for the documentation migration specified in [design.md](design.md) and [implementation-plan.md](implementation-plan.md).

## Branch & Phase Close-Out Policy

- Each implementation phase (**Phase A** → **Phase F**) is developed on `guide-overhaul-phase-<letter>` cut from latest `origin/guide-overhaul` and submitted as its own PR targeting `guide-overhaul` (never `main`), sequentially after the previous phase merges.
- At the end of each phase: run all exit checks, push the branch and open the PR into `guide-overhaul`, record the PR link in this file (commit + push), and provide a ready-to-paste handoff prompt for the next phase.
- Once Phase F passes full verification on `guide-overhaul`, `guide-overhaul` is promoted to `main`.

## Phase Tracker

States: `planned`, `in progress`, `in review`, `done`, `blocked`.

| Phase | Scope | Target Branch | State | PR | Notes |
|---|---|---|---|---|---|
| Phase 1 | Repository, existing guide & codebase audit | — | `done` | — | Audited all 43 pages, `tools/guide.py`, `ci.yml`, `apt` coupling, `gen_theme.py`, firmware/protocol/host ground truth |
| Phase 2 | Decisions Q&A & written design/plan | `guide-overhaul` | `done` | — | Decisions confirmed; design & plan written in `plans/astro_starlight_migration/` |
| Phase A | Astro 5 + Starlight scaffold, `gen_theme.py` token sync, `custom.css`, brand SVGs, `tools/guide.py prepare` | `guide-overhaul` | `done` | [#170](https://github.com/taruntom1/drivelink_v2/pull/170) | Merged into `guide-overhaul` (`9378bc6`). Scaffold, `gui-tokens.css` sync, `--dg-*` tokens, brand/hero SVGs, `tools/guide.py prepare`, `.gitignore` complete |
| Phase B | Reusable components (`PhotoSlot`, `GuiScreenshot`, `WebFlasher`, `ProtocolModules`, `ProtocolCodes`) | `guide-overhaul` | `done` | [#171](https://github.com/taruntom1/drivelink_v2/pull/171) | Merged into `guide-overhaul` (`22a1ec4`). All 5 components + `env.d.ts` + badge/link styles complete |
| Phase C | 10 hand-authored theme-aware inline SVG diagram components | `guide-overhaul` | `done` | [#172](https://github.com/taruntom1/drivelink_v2/pull/172) | Merged into `guide-overhaul` (`7fadc89`). All 10 diagram components under `guide/src/components/diagrams/` with isolated `<defs>` prefixes and 100% `var(--dg-*)` tokens complete |
| Phase D | Migrate 43 pages + author 3 new pages (`concepts/protocol`, `reference/cli`, `reference/vdev`) | `guide-overhaul` | `in review` | [#173](https://github.com/taruntom1/drivelink_v2/pull/173) | All 46 `.mdx` pages under `guide/src/content/docs/` complete (43 migrated verbatim in URL structure and technical fidelity + 3 new deep-dive pages). Verified with `tools/guide.py prepare`, Node 22 Docker `astro check` (0 errors/0 warnings/0 hints), `astro build` (46 doc routes + 404 + Pagefind 46 pages / 2,905 words), HTML audit (0 broken links/anchors, 0 duplicate IDs, 0 missing alt texts, 14/14 screenshots, 6/6 photo slots, 10/10 diagrams), `gen_theme.py --check`, and `validate.py --only gen` |
| Phase E | Remove legacy Python renderer, update `tools/guide.py`, tests, `validate.py`, `docs.yml`, `ci.yml` | `guide-overhaul` | `planned` | — | Depends on Phase D |
| Phase F | `npm ci && npm run build`, link/SVG-ID checks, dark/light browser visual QA | `guide-overhaul` | `planned` | — | Node 22 via local Node or Docker `node:22-alpine` |

## Hardware `PhotoSlot` Checklist

Real photos to drop into `guide/public/images/` after migration:

| Filename | Page | Subject | Status |
|---|---|---|---|
| `bench-esp32-s3-usb.jpg` | `pc/connect` | Bare ESP32-S3-DevKitC-1 connected over USB-to-UART | `placeholder` |
| `bench-motor-encoder-wiring.jpg` | `pc/wire` | Wired bench (ESP32-S3, Pololu G2 18v17, fused 12 V supply, motor/encoder) | `placeholder` |
| `bench-bno055-imu.jpg` | `pc/imu` | Adafruit BNO055 wired to GPIO 8/9 and mounted flat | `placeholder` |
| `pi5-esp32-uart-harness.jpg` | `pi/wire` | Raspberry Pi 5 40-pin header wired to ESP32-S3 UART0 | `placeholder` |
| `robot-on-stands.jpg` | `ros/example` | Two-wheel differential-drive robot raised on bench stands | `placeholder` |
| `reference-parts-kit.jpg` | `reference/bench` | Complete reference build parts kit laid out before assembly | `placeholder` |

## One-Time GitHub Repository Settings Check

Before merging to `main` and triggering `.github/workflows/docs.yml`:
- Confirm **Settings → Pages → Source** is set to **GitHub Actions**.
- Confirm **Settings → Environments → `github-pages`** allows deployments from `main` (for `docs.yml`) as well as `v*` release tags (for `ci.yml`'s `guide-deploy`).
