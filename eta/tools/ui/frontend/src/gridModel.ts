/**
 * The layout of a ui:grid, as plain data: which tiles, in what order, at
 * what size. Eta has already merged any saved layout with the tiles
 * (std/ui/grid.eta), so the tiles arrive in order with their sizes. The
 * page changes that list while the user drags, and sends it back on drop.
 */

import type { UiNode } from './model';
import { str } from './model';

export interface Item {
  key: string;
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

export function itemsOf(grid: UiNode): Item[] {
  const columns = columnsOf(grid);
  return grid.c
    .filter((t) => t.t === 'tile')
    .map((t) => {
      const minW = Math.min(columns, Math.max(1, whole(t.p['min-w'], 1)));
      const minH = Math.max(1, whole(t.p['min-h'], 1));
      return {
        key: keyOf(t),
        w: Math.max(minW, Math.min(columns, whole(t.p.w, columns))),
        h: Math.max(minH, whole(t.p.h, 4)),
        minW,
        minH,
      };
    });
}

/** What a tile is called when it is announced: its 'label, else its child's title, else its key. */
export function labelOf(tile: UiNode): string {
  return str(tile.p.label) || str(tile.c[0]?.p.title) || keyOf(tile);
}

/** `items` with the one at `from` moved to `to`. */
export function moveItem(items: Item[], from: number, to: number): Item[] {
  if (from === to || from < 0 || from >= items.length) return items;
  const out = items.slice();
  const [it] = out.splice(from, 1);
  out.splice(Math.max(0, Math.min(out.length, to)), 0, it);
  return out;
}

/** `items` with tile `key` sized w by h, kept within the grid and its minimum. */
export function resizeItem(items: Item[], key: string, w: number, h: number, columns: number): Item[] {
  return items.map((it) =>
    it.key !== key
      ? it
      : { ...it, w: Math.max(it.minW, Math.min(columns, Math.round(w))), h: Math.max(it.minH, Math.round(h)) },
  );
}

/** The layout as Eta reads it: [[key, w, h], ...]. */
export function wireLayout(items: Item[]): [string, number, number][] {
  return items.map((it) => [it.key, it.w, it.h]);
}

export function layoutKey(items: Item[]): string {
  return JSON.stringify(wireLayout(items));
}

export function sameLayout(a: Item[], b: Item[]): boolean {
  return layoutKey(a) === layoutKey(b);
}

/** How many cells of size `unit`, with `gap` between them, best fit `px`. */
export function spanFromPixels(px: number, unit: number, gap: number): number {
  return Math.max(1, Math.round((px + gap) / (unit + gap)));
}

/** The width of one column of a grid `width` wide. */
export function columnWidth(width: number, columns: number, gap: number): number {
  return Math.max(1, (width - gap * (columns - 1)) / columns);
}
