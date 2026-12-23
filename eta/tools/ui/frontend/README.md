# std.ui front end

The browser side of Eta's visual environment. The Eta process serves this
bundle itself (see `stdlib/native/ui`), so nothing here runs at run
time except the built files.

- **Stack:** SolidJS + TypeScript, built with Vite. Charts use three.js
  `WebGPURenderer` with TSL node materials (WebGPU, falling back to WebGL2).
  Panel help renders LaTeX with Temml (MathML), loaded as a separate chunk
  only when a help drawer first opens. Panel and card icons are
  [Lucide](https://lucide.dev) (`lucide-solid`, ISC licence): only the
  icons named in `src/icons.tsx` are bundled, and the build writes
  Lucide's licence to `licenses/lucide.txt` beside the bundle.
- **Output:** `stdlib/native/ui/web/` (git-ignored), which ships in
  the eta-ui sidecar package.
- **Themes:** `src/theme.css` has the design tokens, Classic's colours and every
  shared rule; `src/sumi.css` lays Sumi, the default, over it. Data colours in
  charts are in `src/chart/color.ts`, a palette for each. `src/theme.ts` chooses.

## Building

The normal CMake build does this for you (`eta_ui_frontend` target, needs
always built, so Node.js + npm are required). By hand:

```sh
cd eta/tools/ui/frontend
npm ci
npm run build        # one-off build
npm run dev          # rebuild on every change
npm run typecheck
npm test             # unit and component tests (Vitest, jsdom)
npm run test:visual  # screenshot tests (Playwright, installed Edge)
```

## Screenshot tests

`visual/` renders fixture scenes (no Eta process) in headless Microsoft Edge
with the WebGL2 backend on SwiftShader (`?renderer=webgl`) and reduced motion,
so output is deterministic. Baselines live in `visual/__screenshots__`.
After an intended visual change:

```sh
npm run test:visual -- --update-snapshots
```

and review the new images before committing them.

## Development loop

Point a running program at the bundle so front-end edits need no `etai`
rebuild:

```sh
# PowerShell
$env:ETA_UI_DEV_DIR = "$PWD\..\..\..\..\stdlib\native\ui\web"
```

Run `npm run dev` in one terminal and your Eta program in another; reload the
page after a rebuild.

## Layout

| Path | Purpose |
|------|---------|
| `src/protocol.ts` | WebSocket framing, binary Float64 buffers, reconnect |
| `src/main.tsx` | App shell, store (keyed reconcile by node id), toasts |
| `src/nodes.tsx` | Element registry: row, column, panel, stat, kv, button, ... |
| `src/widget.tsx` | Elements from packages (`ui:register-widget!`): loading, and the public `mount`/`update`/`destroy` interface |
| `src/chart/Plot.tsx` | Plot frame: canvas, SVG grid, HTML ticks, tooltip, picking |
| `src/chart/engine.ts` | GPU engine: instanced marks, keyed transitions on the GPU |
| `src/chart/scale.ts` | Domains, nice ticks, easing |
| `src/chart/gpu.ts` | Shared TSL helpers; growable instance buffers (`growInstances` moves a mark to a fresh geometry when it outgrows its buffers) |
| `src/chart/Surface.tsx` | 3D surface (CPU-animated mesh, orbit, hover); `'scale "heat"` ramp |
| `src/chart/Heatmap.tsx` | Heatmap as an accessible CSS grid |
| `src/chart/Dag.tsx`, `dagModel.ts` | Causal graph (SVG): layered layout, weighted edges, change cascade, path focus |
| `src/Table.tsx` | TanStack Table + Virtual data grid |
| `src/markdown.ts` | Small markdown renderer for panel help, with lazy Temml maths |
| `src/info.tsx` | Panel help: the ⓘ button and the side drawer |
