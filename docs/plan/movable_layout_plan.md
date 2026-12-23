# Movable layout plan

Status: steps 1 to 3 shipped in 0.4.7 (std/ui/grid.eta; front end
grid.tsx, gridModel.ts; docs/guide/stdlib/ui.md). Step 4 is in Maui's run
pages and the workbench's labs; saving layouts to local/ is still to do.
Step 5, placing a tile anywhere rather than reordering, written 2026-12-24,
for the next Eta release.

Widgets on a page can be moved and resized with the mouse or the keyboard,
and the others make room. Each user's layout is kept. This is a std.ui
feature, so every Eta app can use it; the workbench labs use it first, for
the funder demo at the end of January 2027.

## Rules

- **Dragging stays in the browser.** Eta sees one event per finished move or
  resize, never pointer moves. The page must feel the same however busy the
  VM is, so this does not wait for the VM work
  ([vm_optimisation_plan.md](vm_optimisation_plan.md)).
- **The app owns the layout.** std.ui reports the new layout. The app stores
  it with `ui:set!` and decides where it is saved. std.ui saves nothing on its
  own.
- **Tiles never overlap.** One tile cannot sit behind another: a covered chart
  cannot be read, and the others could not make room. Only a tile being
  dragged is see-through.
- **Widgets are not remounted.** Each tile has a `'key`. Node ids are paths
  of keys, and the page reconciles by id (`main.tsx`, `reconcile(... { key:
  'id' })`), so a tile that moves keeps its component. A chart keeps its zoom,
  and a picker keeps its selection.
- **Nothing breaks without a saved layout.** The app's own order and sizes
  are the default. A saved layout that names tiles which no longer exist, or
  leaves out new ones, still gives a whole page.

## 1. std.ui: `ui:grid` and `ui:tile`

```scheme
(ui:grid 'columns 12 'row-height 80
         'layout (ui:get s 'honesty-layout)   ; #f: the defaults below
         'on-layout (lambda (l) (ui:set! s 'honesty-layout l))
  (ui:tile 'key "ic"     'w 8 'h 5 (ic-plot s))
  (ui:tile 'key "folds"  'w 8 'h 4 (fold-bars s))
  (ui:tile 'key "dsr"    'w 4 'h 4 (dsr-panel s))
  (ui:tile 'key "seeds"  'w 4 'h 3 (seeds-panel s)))
```

**The grid.** It has `'columns`, 12 by default, and `'row-height` in pixels.
Tiles are placed in order, row by row: CSS grid with `grid-auto-flow: dense`,
so a small tile fills a gap left by a large one. That placement is what
"auto-rearrange" means here. There are no free positions and no overlaps.

**A tile.** `'w` is its width in columns and `'h` its height in rows. The
optional `'min-w` and `'min-h` stop a resize from squeezing a chart until it
cannot be read. The tile's child fills it.

**A layout** (until step 5) is a list of `(key w h)`, in order. `ui:grid` merges it with the
tiles before rendering:
- Saved tiles come in their saved order, with their saved sizes.
- Keys the app no longer has are dropped.
- New tiles go at the end, with their own sizes.
- Sizes are clamped to the grid and to each tile's minimum.

**`on-layout`** receives the merged layout after a move or resize, as the same
list, with keys as strings. A "Reset layout" button sets the stored layout to
`#f`. `(ui:grid-layout grid)` gives the layout a grid shows, after the merge.

**Narrow windows.** Below a set width, say 900 px, tiles stack in one column
in order. A move there changes the order and keeps every tile's `w` and `h`.

Tests (Eta, `std/ui` tests):
- The merge, for each case above.
- Clamping.
- An empty layout and an unknown key.
- That the rendered ids are the keys.

## 2. The page: dragging, resizing, keyboard

A `Grid` component in the front end (`grid.tsx`, registered in `nodes.tsx`).

- **Moving.** You drag a tile by its handle: the panel's title bar, or a grip
  for a tile without one. You can't drag it by its body, because charts,
  tables and dials there take the pointer. While you drag, the tile goes
  translucent (about 60% opacity) and follows the pointer, so you can see
  what is under it. A placeholder shows where it will go, and the other
  tiles slide aside, animated with FLIP. Escape cancels.
- **Resizing.** A corner handle sizes the tile, snapping to whole columns and
  rows.
- **Keyboard.** The handle can take focus. The arrow keys move the tile one
  place, Shift with the arrow keys resizes it, and Escape puts it back. Each
  change is announced in an `aria-live` region ("Seeds moved to position 3").
- **On drop.** The page applies the new layout at once and sends one event,
  `{layout: [[key, w, h], ...]}`. It keeps that layout until a render from
  Eta carries it, so the tile doesn't jump back while Eta catches up.
- **Charts** follow their tile's size. Checked: Plot, Surface and the DAG
  redraw on `ResizeObserver`; the heatmap is a CSS grid; the table's virtual
  scroller watches its own size.

Tests (vitest):
- Order after a move.
- Resizing with snap and clamp.
- The keyboard moves.
- Escape cancels.
- The event's shape.
- Optimistic layout, then the server's.
- A keyed tile is not remounted when it moves.

## 3. Docs and release

- `docs/guide/stdlib/ui.md`: the grid, tiles, the layout format and a short
  example. The rule that the app saves the layout.
- Release notes. The apps use it only after the next Eta release (0.4.7), as
  with `ui:dial` and the file picker.

## 4. The workbench

- **ETF Rotation first.** The Portfolio, Honesty, Training and Drivers tabs
  are today nested `ui:row` and `ui:column` with fixed widths. Each becomes a
  `ui:grid` whose tiles are its panels, with default sizes that look like
  today's page.
- **Then the Causal Lab steps.**
- **Saving.** A layout is the user's, not the study's. It is kept per lab and
  tab ("portfolio/honesty") in the user's settings under `local/`, beside the
  other things `common.store` keeps. Saving a study doesn't carry it.
- **"Reset layout".** Each tab has one in its header.
- **Tests.** Every tab still renders with no saved layout, with an old one,
  and with one that names a panel that has since been removed.

## 5. Placing a tile anywhere

Steps 1 to 4 reorder: a layout was `(key w h)` in order, and dropping on a
tile took that tile's place in the order. "Put Seeds under IC" could not be
said. Now:

- **A layout is `(key x y w h)`**, the column and row of the top-left cell,
  then the size, in reading order.
- **Push, then rise.** A tile dropped onto others pushes them down, in a
  cascade; then every tile rises as far as it can. Dropped on the lower half
  of a tile, it goes under that tile instead. Resizing pushes the same way.
  No overlaps, no gaps above a tile. Eta (`%ug-merge`) and the page
  (`gridModel.ts`) apply the same rules, so a stale, hand-edited or
  overlapping layout still gives a whole page.
- **Old layouts still load.** `(key w h)` entries are placed in their order
  at the first free place, then raised, much as 0.4.7 showed them.
- **Keyboard.** Left and right move a column; up takes the place of the
  nearest tile above; down goes under the nearest tile below.
- **Narrow windows** stack tiles in reading order; a move there changes the
  order.
- **Apps.** Maui and the workbench store whatever `on-layout` gives; their
  saved layouts upgrade on the next move. Maui's test that sends a
  `(key w h)` layout and reads it back expects `(key x y w h)` once it runs
  on this Eta.

## Later, not in this plan

- **Hiding and showing tiles:** a tile menu, plus a list of hidden tiles to
  bring back.
- **"Create Lab":** a gallery to drag panels from. That needs each panel to
  declare what it needs (data, folds, a backtest), and the gallery to offer
  only panels whose needs the study can meet. It is a plan of its own.

## Order and size

1. std.ui grid, tile and merge, with tests: about 1 day.
2. The page, with dragging, resizing, keyboard and tests: 2 to 3 days.
3. Docs, then the 0.4.7 release.
4. The workbench's ETF Rotation tabs, then the Causal Lab: 1 to 2 days.

## Acceptance

- Moving a tile on the Honesty tab: the others reflow while you drag, and on
  drop exactly one event reaches Eta.
- After a restart the layout is the same. "Reset layout" restores the
  defaults.
- A chart that has been zoomed keeps its zoom when its tile is moved.
- Everything is doable with the keyboard alone.
- No tab breaks with a missing, stale or empty saved layout.
