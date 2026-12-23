import { describe, expect, it } from 'vitest';
import type { Item } from './gridModel';
import {
  cellFromPixels,
  columnWidth,
  columnsOf,
  compact,
  itemsOf,
  labelOf,
  moveTo,
  nudge,
  overlaps,
  resizeTo,
  rowHeightOf,
  sameLayout,
  spanFromPixels,
  wireLayout,
} from './gridModel';
import { n } from './testing';

const tile = (key: string, p: Record<string, unknown> = {}, title?: string) =>
  n('tile', { key, ...p }, title ? [n('panel', { title }, [], `r/${key}/0`)] : [], `r/${key}`);

const item = (key: string, x: number, y: number, w: number, h: number): Item => ({ key, x, y, w, h, minW: 1, minH: 1 });

/** The layout as [key, x, y, w, h] rows, for short expectations. */
const rows = (items: Item[]) => wireLayout(items);

const noOverlaps = (items: Item[]) =>
  items.every((a, i) => items.every((b, j) => i === j || !overlaps(a, b)));

describe('gridModel', () => {
  it('reads columns and row height, with defaults', () => {
    expect(columnsOf(n('grid'))).toBe(12);
    expect(columnsOf(n('grid', { columns: 6 }))).toBe(6);
    expect(columnsOf(n('grid', { columns: 0 }))).toBe(1);
    expect(rowHeightOf(n('grid'))).toBe(80);
    expect(rowHeightOf(n('grid', { 'row-height': 60 }))).toBe(60);
  });

  it('reads placed tiles at their places, in reading order', () => {
    const g = n('grid', { columns: 12 }, [
      tile('a', { x: 0, y: 2, w: 6, h: 4 }),
      tile('c', { x: 0, y: 0, w: 3, h: 2, 'min-w': 2 }),
      tile('b', { x: 6, y: 0, w: 6, h: 4 }),
    ]);
    expect(itemsOf(g)).toEqual([
      { key: 'c', x: 0, y: 0, w: 3, h: 2, minW: 2, minH: 1 },
      { key: 'b', x: 6, y: 0, w: 6, h: 4, minW: 1, minH: 1 },
      { key: 'a', x: 0, y: 2, w: 6, h: 4, minW: 1, minH: 1 },
    ]);
  });

  it('places tiles that carry no place at the first free place, as grid.eta does', () => {
    const g = n('grid', { columns: 6 }, [tile('a', { w: 4, h: 2, 'min-w': 2 }), tile('b', { w: 2, h: 1 }), tile('c', { w: 9, h: 0, 'min-h': 2 })]);
    expect(rows(itemsOf(g))).toEqual([
      ['a', 0, 0, 4, 2],
      ['b', 4, 0, 2, 1],
      ['c', 0, 2, 6, 2],
    ]);
  });

  it('keeps tiles from Eta apart and raised even if they arrive overlapping or low', () => {
    const g = n('grid', {}, [tile('a', { x: 0, y: 0, w: 6, h: 4 }), tile('b', { x: 2, y: 1, w: 6, h: 2 }), tile('c', { x: 20, y: 9, w: 3, h: 2 })]);
    const items = itemsOf(g);
    expect(noOverlaps(items)).toBe(true);
    expect(rows(items)).toEqual([
      ['a', 0, 0, 6, 4],
      ['c', 9, 0, 3, 2],
      ['b', 2, 4, 6, 2],
    ]);
  });

  it('takes a numeric key as a string', () => {
    expect(itemsOf(n('grid', {}, [tile('x', { key: 7 })]))[0].key).toBe('7');
  });

  it("labels a tile by its 'label, else its child's title, else its key", () => {
    expect(labelOf(tile('a', { label: 'Seeds' }, 'Other'))).toBe('Seeds');
    expect(labelOf(tile('a', {}, 'Other seeds'))).toBe('Other seeds');
    expect(labelOf(tile('a'))).toBe('a');
  });

  it('compacts: every tile rises as far as it can, in reading order', () => {
    expect(rows(compact([item('a', 0, 3, 4, 2), item('b', 4, 5, 4, 2), item('c', 0, 9, 8, 1)]))).toEqual([
      ['a', 0, 0, 4, 2],
      ['b', 4, 0, 4, 2],
      ['c', 0, 2, 8, 1],
    ]);
  });

  // Three side by side, each 4 by 2.
  const abc = () => [item('a', 0, 0, 4, 2), item('b', 4, 0, 4, 2), item('c', 8, 0, 4, 2)];

  it('moves a tile under another: dropped on its lower half', () => {
    expect(rows(moveTo(abc(), 'a', 4, 1, 12))).toEqual([
      ['b', 4, 0, 4, 2],
      ['c', 8, 0, 4, 2],
      ['a', 4, 2, 4, 2],
    ]);
  });

  it('moves a tile above another: dropped on its upper half, the other moves down', () => {
    expect(rows(moveTo(abc(), 'a', 4, 0, 12))).toEqual([
      ['a', 4, 0, 4, 2],
      ['c', 8, 0, 4, 2],
      ['b', 4, 2, 4, 2],
    ]);
  });

  it('pushes a whole column down, and a tile dropped low rises to the first free row', () => {
    const stack = [item('a', 0, 0, 4, 2), item('b', 0, 2, 4, 2), item('c', 0, 4, 4, 2), item('d', 4, 0, 4, 2)];
    expect(rows(moveTo(stack, 'd', 0, 0, 12))).toEqual([
      ['d', 0, 0, 4, 2],
      ['a', 0, 2, 4, 2],
      ['b', 0, 4, 4, 2],
      ['c', 0, 6, 4, 2],
    ]);
    expect(rows(moveTo(stack, 'd', 0, 40, 12)).at(-1)).toEqual(['d', 0, 6, 4, 2]);
  });

  it('keeps a moved tile within the grid', () => {
    expect(rows(moveTo(abc(), 'a', 30, -5, 12))[0]).toEqual(['b', 4, 0, 4, 2]);
    expect(moveTo(abc(), 'a', 30, -5, 12).find((i) => i.key === 'a')).toMatchObject({ x: 8 });
    expect(noOverlaps(moveTo(abc(), 'a', 30, -5, 12))).toBe(true);
  });

  it('resizes within the grid and the minimum, pushing the tiles below down', () => {
    const items = [{ ...item('a', 0, 0, 3, 3), minW: 2, minH: 2 }, item('b', 0, 3, 6, 2)];
    expect(rows(resizeTo(items, 'a', 99, 1, 6))).toEqual([
      ['a', 0, 0, 6, 2],
      ['b', 0, 2, 6, 2],
    ]);
    expect(rows(resizeTo(items, 'a', 1, 5.4, 6))).toEqual([
      ['a', 0, 0, 2, 5],
      ['b', 0, 5, 6, 2],
    ]);
    // Wider from column 4: kept within the grid.
    expect(resizeTo([item('a', 4, 0, 2, 2)], 'a', 12, 2, 6)[0]).toMatchObject({ w: 2 });
  });

  it('nudges from the keyboard: a column sideways, past the next tile up or down', () => {
    // In reading order, as the page always has them.
    const items = [item('a', 0, 0, 6, 2), item('c', 6, 0, 6, 4), item('b', 0, 2, 6, 2)];
    expect(rows(nudge(items, 'a', 0, 1, 12))).toEqual([
      ['b', 0, 0, 6, 2],
      ['c', 6, 0, 6, 4],
      ['a', 0, 2, 6, 2],
    ]);
    expect(rows(nudge(items, 'b', 0, -1, 12))).toEqual([
      ['b', 0, 0, 6, 2],
      ['c', 6, 0, 6, 4],
      ['a', 0, 2, 6, 2],
    ]);
    // Nothing below a, nothing above it: the same list back.
    expect(nudge(items, 'b', 0, 1, 12)).toBe(items);
    expect(nudge(items, 'a', 0, -1, 12)).toBe(items);
    expect(nudge(items, 'a', -1, 0, 12)).toBe(items);
    expect(rows(nudge([item('a', 0, 0, 4, 2)], 'a', 1, 0, 12))).toEqual([['a', 1, 0, 4, 2]]);
  });

  it('writes the layout as Eta reads it and compares layouts', () => {
    expect(wireLayout([item('a', 0, 0, 4, 2), item('b', 4, 0, 8, 4)])).toEqual([
      ['a', 0, 0, 4, 2],
      ['b', 4, 0, 8, 4],
    ]);
    expect(sameLayout(abc(), abc())).toBe(true);
    expect(sameLayout(abc(), moveTo(abc(), 'a', 4, 0, 12))).toBe(false);
  });

  it('turns pixels into whole cells', () => {
    expect(columnWidth(1188, 12, 12)).toBe(88);
    expect(spanFromPixels(88, 88, 12)).toBe(1);
    expect(spanFromPixels(390, 88, 12)).toBe(4);
    expect(spanFromPixels(10, 88, 12)).toBe(1);
    expect(spanFromPixels(-500, 88, 12)).toBe(1);
    expect(cellFromPixels(0, 88, 12)).toBe(0);
    expect(cellFromPixels(440, 88, 12)).toBe(4);
    expect(cellFromPixels(-30, 88, 12)).toBe(0);
  });
});
