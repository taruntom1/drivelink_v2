# DriveLink guide writing rules

Write for someone with the released packages and no prior embedded or ROS
experience. Use plain English, second person and short sentences. Keep one task
per page. State what the reader needs and what they will have at the end.

- Give each step an observable result. Copy labels and messages from the
  running product. Explain each term on first use or link to the glossary.
- Put copyable commands in fenced blocks with no prompt or output. Try them
  with the shipped packages. Keep Windows/Ubuntu and Lyrical/Jazzy choices
  together using Starlight `<Tabs>` / `<TabItem>`. Use generated protocol
  components (`<ProtocolModules>`, `<ProtocolCodes>`) for reference tables and
  short, meaningful link labels.
- Put a `<Aside type="danger" title="Safety">` callout before anything that can
  move a motor. Include wheels off the ground, a current-limited supply, a low
  duty cap and a hand on the power switch. Use `<Aside type="caution"
  title="Warning">` before anything that erases settings.
- Add GUI screenshots through `guide/screenshots.json` and `<GuiScreenshot
  scenario="..." />`. Write alt text about the information the picture conveys.
  The build pairs light and dark 1920×1080 images and renders a placeholder
  locally when screenshots are not staged. Use `<PhotoSlot>` for physical
  hardware photos under `guide/public/images/`.
- Put hand-authored inline SVG diagrams in `guide/src/components/diagrams/`.
  Bind every fill, stroke and text color to `var(--dg-*)` tokens (no hardcoded
  theme colors) and give every `<defs>` ID (`<marker>`, `<pattern>`,
  `<linearGradient>`) a component-unique prefix so multiple diagrams on one
  page never collide.
- Add `.mdx` pages under `guide/src/content/docs/`, register non-index pages in
  `guide/astro.config.mjs` (`sidebar`), and keep page paths and headings
  stable. Use `/drivelink_v2/.../` trailing-slash paths for internal links.
  Keep scripts, styles, fonts and images local. Release assets and official
  documentation can be links.

From the repository root, ensure Python 3 with PyYAML and Node 22 (`node`,
`npm`) are installed (`sudo sh tools/setup_linux.sh guide` on Ubuntu), install
dependencies once with `npm --prefix guide ci`, then run `python tools/guide.py
build`, `python tools/guide.py serve` and `python tools/guide.py check` (or
`python tools/guide.py prepare` followed by `npm --prefix guide run dev` while
editing). See [Development](../docs/development.md) for the full setup and
release inputs.
