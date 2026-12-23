/**
 * The layout of a ui:grid, as plain data: where each tile is and how big.
 * Eta has already merged any saved layout with the tiles
 * (std/ui/grid.eta), so the tiles arrive placed. The page changes the
 * layout while the user drags, and sends it back on drop.
 *
 * The rules match grid.eta: tiles never overlap; a tile put onto others
 * pushes them down; then every tile rises as far as it can.
 */

import type { UiNode } from './model';
import { str } from './model';

export interface Item {
  key: string;
  /** Column of the top-left cell, from 0. */
  x: number;
  /** Row of the top-left cell, from 0. */
  y: number;
  /** Width in columns. */
  w: number;
  /** Height in rows. */
  h: number;
  minW: number;
  minH: number;
}

const whole = (v: unknown, fallback: number): number =>
  typeof v === 'number' && Number.isFinite(v) ? Math.round(v) : fallback;

export function columnsOf(grid: UiNode): number {
  return Math.max(1, whole(grid.p.columns, 12));
}

export function rowHeightOf(grid: UiNode): number {
  return Math.max(16, whole(grid.p['row-height'], 80));
}

/** A tile's key: the last part of its id, which Eta built from its 'key. */
export function keyOf(tile: UiNode): string {
  const k = str(tile.p.key);
  return k !== '' ? k : tile.id.slice(tile.id.lastIndexOf('/') + 1);
}

// ------------------------------------------------------------------ rules

export const overlaps = (a: Item, b: Item): boolean =>
  a.x < b.x + b.w && b.x < a.x + a.w && a.y < b.y + b.h && b.y < a.y + a.h;

const free = (it: Item, placed: Item[]) => !placed.some((p) => overlaps(it, p));

/** By row, then by column. */
const reading = (a: Item, b: Item) => a.y - b.y || a.x - b.x;

/** `it` moved down until it overlaps nothing in `placed`. */
function drop(it: Item, placed: Item[]): Item {
  let y = it.y;
  while (!free({ ...it, y }, placed)) y++;
  return y === it.y ? it : { ...it, y };
}

/** `it` at the first free place: the top row first, then left first. */
function fit(it: Item, placed: Item[], columns: number): Item {
  for (let y = 0; ; y++) {
    for (let x = 0; x + it.w <= columns; x++) {
      const at = { ...it, x, y };
      if (free(at, placed)) return at;
    }
  }
}

/** Every tile raised as far as it can go, top ones first; in reading order. */
export function compact(items: Item[]): Item[] {
  const placed: Item[] = [];
  for (const it of items.slice().sort(reading)) {
    let y = it.y;
    while (y > 0 && free({ ...it, y: y - 1 }, placed)) y--;
    placed.push(y === it.y ? it : { ...it, y });
  }
  return placed.sort(reading);
}

/** `fixed` where they are; each of `others` where it is or, if that is taken, below; then all rise. */
function settle(fixed: Item[], others: Item[]): Item[] {
  const placed = fixed.slice();
  for (const it of others.slice().sort(reading)) placed.push(drop(it, placed));
  return compact(placed);
}

// ------------------------------------------------------------------ reading

/**
 * The grid's tiles, placed. Tiles from Eta carry x and y; one without
 * (a grid from an older Eta) takes the first free place, as grid.eta does.
 */
export function itemsOf(grid: UiNode): Item[] {
  const columns = columnsOf(grid);
  const wanted = grid.c
    .filter((t) => t.t === 'tile')
    .map((t) => {
      const minW = Math.min(columns, Math.max(1, whole(t.p['min-w'], 1)));
      const minH = Math.max(1, whole(t.p['min-h'], 1));
      const w = Math.max(minW, Math.min(columns, whole(t.p.w, columns)));
      const h = Math.max(minH, whole(t.p.h, 4));
      const placed = typeof t.p.x === 'number' && typeof t.p.y === 'number';
      const item: Item = {
        key: keyOf(t),
        x: placed ? Math.max(0, Math.min(columns - w, whole(t.p.x, 0))) : 0,
        y: placed ? Math.max(0, whole(t.p.y, 0)) : 0,
        w,
        h,
        minW,
        minH,
      };
      return { placed, item };
    });
  const placed: Item[] = [];
  for (const it of wanted.filter((x) => x.placed).map((x) => x.item).sort(reading)) placed.push(drop(it, placed));
  for (const it of wanted.filter((x) => !x.placed).map((x) => x.item)) placed.push(fit(it, placed, columns));
  return compact(placed);
}

/** What a tile is called when it is announced: its 'label, else its child's title, else its key. */
export function labelOf(tile: UiNode): string {
  return str(tile.p.label) || str(tile.c[0]?.p.title) || keyOf(tile);
}

// ----------------------------------------------------------------- changes

/**
 * `items` with tile `key` put with its top-left cell at (x, y). Dropped on
 * the lower half of a tile, it goes under that tile; on the upper half, or
 * anywhere else that is taken, the tiles there move down. Then all rise.
 */
export function moveTo(items: Item[], key: string, x: number, y: number, columns: number): Item[] {
  const it = items.find((i) => i.key === key);
  if (!it) return items;
  const others = items.filter((i) => i.key !== key);
  const moved = { ...it, x: Math.max(0, Math.min(columns - it.w, Math.round(x))), y: Math.max(0, Math.round(y)) };
  for (let guard = 0; guard <= others.length; guard++) {
    const under = others.find((o) => overlaps(moved, o) && moved.y >= o.y + o.h / 2);
    if (!under) break;
    moved.y = under.y + under.h;
  }
  return settle([moved], others);
}

/** `items` with tile `key` sized w by h, within the grid and its minimum; the tiles in the way move down. */
export function resizeTo(items: Item[], key: string, w: number, h: number, columns: number): Item[] {
  const it = items.find((i) => i.key === key);
  if (!it) return items;
  const sized = {
    ...it,
    w: Math.max(it.minW, Math.min(columns - it.x, Math.round(w))),
    h: Math.max(it.minH, Math.round(h)),
  };
  return settle(
    [sized],
    items.filter((i) => i.key !== key),
  );
}

const sharesColumns = (a: Item, b: Item) => a.x < b.x + b.w && b.x < a.x + a.w;

/**
 * One keyboard step for tile `key`: left and right by a column; up to take
 * the place of the nearest tile above it, which moves down; down to go
 * under the nearest tile below it. `items` itself when the tile can't go.
 */
export function nudge(items: Item[], key: string, dx: number, dy: number, columns: number): Item[] {
  const it = items.find((i) => i.key === key);
  if (!it) return items;
  let out = items;
  if (dx !== 0) {
    out = moveTo(items, key, it.x + dx, it.y, columns);
  } else if (dy < 0) {
    const above = items.filter((o) => o.key !== key && o.y < it.y && sharesColumns(o, it)).sort((a, b) => b.y - a.y)[0];
    if (above) out = moveTo(items, key, it.x, above.y, columns);
  } else if (dy > 0) {
    const below = items.filter((o) => o.key !== key && o.y > it.y && sharesColumns(o, it)).sort((a, b) => a.y - b.y)[0];
    if (below) out = moveTo(items, key, it.x, below.y + below.h, columns);
  }
  return sameLayout(out, items) ? items : out;
}

// -------------------------------------------------------------------- wire

/** The layout as Eta reads it: [[key, x, y, w, h], ...]. */
export function wireLayout(items: Item[]): [string, number, number, number, number][] {
  return items.map((it) => [it.key, it.x, it.y, it.w, it.h]);
}

export function layoutKey(items: Item[]): string {
  return JSON.stringify(wireLayout(items));
}

export function sameLayout(a: Item[], b: Item[]): boolean {
  return layoutKey(a) === layoutKey(b);
}

// ------------------------------------------------------------------ pixels

/** How many cells of size `unit`, with `gap` between them, best fit `px`. */
export function spanFromPixels(px: number, unit: number, gap: number): number {
  return Math.max(1, Math.round((px + gap) / (unit + gap)));
}

/** The cell nearest an offset of `px` from the grid's edge, for cells of size `unit` with `gap` between them. */
export function cellFromPixels(px: number, unit: number, gap: number): number {
  return Math.max(0, Math.round(px / (unit + gap)));
}

/** The width of one column of a grid `width` wide. */
export function columnWidth(width: number, columns: number, gap: number): number {
  return Math.max(1, (width - gap * (columns - 1)) / columns);
}
