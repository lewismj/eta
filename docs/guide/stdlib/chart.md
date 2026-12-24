# std.chart

[← Stdlib Reference](./README.md) · [Language Guide](../../language_guide.md) · [std.ui](./ui.md)

GPU-rendered charts for [std.ui](./ui.md) apps (WebGPU, falling back to
WebGL2). Marks animate between renders: keyed points and bars move and
resize, lines and areas morph point by point, heatmap cells recolour.

```scheme
(import std.ui std.chart)

(chart:plot
  'title "Exposure profile"
  'x (chart:axis "Years" 'format "num")
  'y (chart:axis "Exposure" 'format "usd")
  (chart:band times p05 p95 'series "EPE")
  (chart:line times epe 'label "EPE")
  (chart:line times ene 'label "ENE"))
```

## Plots and marks

| Symbol | Description |
| --- | --- |
| `(chart:plot . marks)` | 2D plot. `'title`, `'subtitle`, `'x`/`'y` axes, `'height`. Wheel zooms x, drag pans, double-click resets. Hover shows a crosshair (lines) or a tooltip (points, bars). |
| `(chart:axis label)` | `'format`, `'min`, `'max`, `'zero`. |
| `(chart:line xs ys)` | Line; `'label` (legend), `'width`, `'emphasis`. Non-numbers break the line. |
| `(chart:area xs ys)` | Fill to `'baseline` or `'lower`; `'fill "gradient"` (default) or `"band"`, `'opacity`, `'series` (share a line's colour). |
| `(chart:band xs lo hi)` | Flat band between two series, e.g. a quantile range. |
| `(chart:points rows)` | Scatter: `'x`, `'y`, `'key` field specs (required), `'label` (field shown in each point's tooltip), `'series` (name in the legend, drawn as a dot), `'slot`, `'size`, `'selected`, `'on-select` (row). |
| `(chart:bars categories amounts)` | Horizontal bars keyed by category; `'selected`, `'on-select` (category). |
| `(chart:heatmap rows cols cells)` | Matrix of coloured cells; `cells` is a list of rows or a flat row-major vector. `'scale "diverging"` (default, symmetric around 0) or `"sequential"`, `'min`, `'max`, `'format`, `'show-values`, `'selected-row`, `'on-select` (row label, column label). |
| `(chart:surface xs ys zs)` | Lit 3D surface; `zs` has `(length ys)` rows of `(length xs)` values. `'x`, `'y`, `'z` axes. `'scale "heat"` colours by a multi-hue heat-map ramp (indigo → magenta → orange → yellow) instead of the default one-hue blue. Drag to orbit, wheel to zoom, hover for values. |
| `(chart:dag nodes edges)` | Causal graph (directed, acyclic), laid out left to right in layers. Nodes: ids, or maps with `'id`, `'label`, `'value` (number or string), `'format`, `'group` (`"driver"`, `"latent"`, `"control"`, `"outcome"`), `'note` (tooltip), `'x` `'y` (pinned position, 0..1; when every node has one the graph is drawn there), `'mark` (`"conditioned"`, `"intervened"`), `'badge` (short pill). Edges: `(from to)`, `(from -> to [weight])`, `(from <-> to)`, `(from -- to)`, or maps with `'from`, `'to`, `'weight` (signed: colour and thickness), `'label`, `'format`, `'kind` (`"directed"`, `"undirected"`, `"bidirected"`; only directed edges must be acyclic), `'tone` (`"open"`, `"blocked"`, `"causal"`, `"removed"`, `"muted"`). `'selected`, `'selectable` (ids), `'selected-edge` (`"a->b"`), `'arrows`, `'on-select` (node id), `'on-edge` (from, to: an edge clicked), `'on-connect` (from, to: a node dragged onto another). When values change, a pulse travels downstream from the nodes that moved; when the graph changes, nodes glide to their new places; hover traces every path through a node. |
| `(chart:timeline lanes . props)` | Lanes of time, one per row (an actor, a thread, a job). Times are microseconds. Lanes: ids, or maps with `'id`, `'label`, `'note` (hover). `'spans`: maps with `'lane`, `'start`, `'end`, optional `'tone` (`"busy"`, `"waiting"`, `"error"`, `"muted"`) and `'label`. `'marks`: maps with `'lane`, `'at`, optional `'kind` (`"start"`, `"end"`, `"error"`, `"link"`, `"point"`) and `'label`. `'arrows`: maps with `'from`, `'to` (lanes), `'at` and `'label`, drawn between the lanes at that instant. `'window` shows only the last `window` microseconds up to the latest time (or `'now`), so a live timeline scrolls. `'title`, `'subtitle`, `'height` (scrolls when taller), `'selected` (lane id), `'on-select` (lane id). Hover shows each item's label and duration. |

```scheme
(chart:dag
  (list (hash-map 'id "oil" 'label "Oil" 'value 0.1 'format "pct" 'group "driver")
        (hash-map 'id "hazard" 'label "Hazard" 'value 0.021 'format "pct")
        (hash-map 'id "cva" 'label "CVA" 'value 41800.0 'format "usd" 'group "outcome"))
  '(("oil" -> "hazard" 2.91) ("hazard" -> "cva"))
  'selectable '("oil")
  'on-select (lambda (id) (ui:set! s 'driver id)))
```

## Colour

Colours follow a validated, colour-vision-deficiency-safe palette: series take
eight fixed slots in order (never cycled), sequential scales use one hue, and
diverging scales run blue to red through a neutral grey. Text always uses
text colours, never series colours.

## Data

Numeric columns of 16 or more values are sent as binary Float64 buffers, so
long series and large grids cost no JSON encoding.

---

**Source:** [`stdlib/std/chart.eta`](../../../stdlib/std/chart.eta)
