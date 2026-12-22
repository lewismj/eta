import { describe, expect, it } from 'vitest';
import {
  columnWidth,
  columnsOf,
  itemsOf,
  labelOf,
  moveItem,
  resizeItem,
  rowHeightOf,
  sameLayout,
  spanFromPixels,
  wireLayout,
} from './gridModel';
import { n } from './testing';

const tile = (key: string, p: Record<string, unknown> = {}, title?: string) =>
  n('tile', { key, ...p }, title ? [n('panel', { title }, [], `r/${key}/0`)] : [], `r/${key}`);

describe('gridModel', () => {
  it('reads columns and row height, with defaults', () => {
    expect(columnsOf(n('grid'))).toBe(12);
    expect(columnsOf(n('grid', { columns: 6 }))).toBe(6);
    expect(columnsOf(n('grid', { columns: 0 }))).toBe(1);
    expect(rowHeightOf(n('grid'))).toBe(80);
    expect(rowHeightOf(n('grid', { 'row-height': 60 }))).toBe(60);
  });

  it('reads tiles in order with their sizes, defaults and minimums', () => {
    const g = n('grid', { columns: 6 }, [tile('a', { w: 4, h: 2, 'min-w': 2 }), tile('b'), tile('c', { w: 9, h: 0, 'min-h': 2 })]);
    expect(itemsOf(g)).toEqual([
      { key: 'a', w: 4, h: 2, minW: 2, minH: 1 },
      { key: 'b', w: 6, h: 4, minW: 1, minH: 1 },
      { key: 'c', w: 6, h: 2, minW: 1, minH: 2 },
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

  it('moves an item, and leaves the list alone for a move to the same place', () => {
    const items = itemsOf(n('grid', {}, [tile('a'), tile('b'), tile('c')]));
    expect(moveItem(items, 0, 2).map((i) => i.key)).toEqual(['b', 'c', 'a']);
    expect(moveItem(items, 2, 0).map((i) => i.key)).toEqual(['c', 'a', 'b']);
    expect(moveItem(items, 1, 1)).toBe(items);
    expect(moveItem(items, 0, 9).map((i) => i.key)).toEqual(['b', 'c', 'a']);
  });

  it('resizes within the grid and the minimum', () => {
    const items = itemsOf(n('grid', { columns: 6 }, [tile('a', { w: 3, h: 3, 'min-w': 2, 'min-h': 2 }), tile('b')]));
    expect(resizeItem(items, 'a', 9, 1, 6)[0]).toMatchObject({ w: 6, h: 2 });
    expect(resizeItem(items, 'a', 1, 5.4, 6)[0]).toMatchObject({ w: 2, h: 5 });
    expect(resizeItem(items, 'a', 4, 4, 6)[1]).toBe(items[1]);
  });

  it('writes the layout as Eta reads it and compares layouts', () => {
    const items = itemsOf(n('grid', {}, [tile('a', { w: 4, h: 2 }), tile('b', { w: 8 })]));
    expect(wireLayout(items)).toEqual([
      ['a', 4, 2],
      ['b', 8, 4],
    ]);
    expect(sameLayout(items, items.slice())).toBe(true);
    expect(sameLayout(items, moveItem(items, 0, 1))).toBe(false);
  });

  it('turns pixels into whole cells', () => {
    expect(columnWidth(1188, 12, 12)).toBe(88);
    expect(spanFromPixels(88, 88, 12)).toBe(1);
    expect(spanFromPixels(390, 88, 12)).toBe(4);
    expect(spanFromPixels(10, 88, 12)).toBe(1);
    expect(spanFromPixels(-500, 88, 12)).toBe(1);
  });
});
