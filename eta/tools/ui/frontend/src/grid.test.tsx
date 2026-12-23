// @vitest-environment jsdom
import { cleanup, fireEvent, render, screen } from '@solidjs/testing-library';
import { createSignal } from 'solid-js';
import { afterEach, beforeAll, describe, expect, it } from 'vitest';
import type { UiNode } from './model';
import { Grid } from './grid';
import { NodeView } from './nodes';
import { captureSent, n } from './testing';

beforeAll(() => {
  // jsdom has no PointerEvent, and without it testing-library sends a plain
  // Event with no button or coordinates; a MouseEvent carries them.
  if (typeof globalThis.PointerEvent === 'undefined') {
    globalThis.PointerEvent = class extends MouseEvent {} as unknown as typeof PointerEvent;
  }
});
afterEach(cleanup);

/** A tile as Eta sends it: placed at (x, y) when they are given. */
const tile = (key: string, w: number, h: number, title: string, x?: number, y?: number) =>
  n(
    'tile',
    x === undefined ? { key, w, h } : { key, x, y, w, h },
    [n('panel', { title }, [n('text', { text: `${title} body` }, [], `r/${key}/0/0`)], `r/${key}/0`)],
    `r/${key}`,
  );

const grid = (tiles: UiNode[], p: Record<string, unknown> = { 'on-layout': { $h: 'r#on-layout' } }) =>
  n('grid', { columns: 12, 'row-height': 80, ...p }, tiles, 'r');

/** Three side by side, each 4 by 2. */
const abc = () => [tile('a', 4, 2, 'Alpha', 0, 0), tile('b', 4, 2, 'Beta', 4, 0), tile('c', 4, 2, 'Gamma', 8, 0)];
/** Alpha over Beta on the left, Gamma on the right. */
const stacked = () => [tile('a', 6, 2, 'Alpha', 0, 0), tile('c', 6, 4, 'Gamma', 6, 0), tile('b', 6, 2, 'Beta', 0, 2)];

const show = (g: UiNode) => render(() => <Grid node={g} child={(c) => <NodeView node={c} />} />);
const order = (c: HTMLElement) => Array.from(c.querySelectorAll<HTMLElement>('.grid-tile')).map((el) => el.dataset.key);
const tileEl = (c: HTMLElement, key: string) => c.querySelector<HTMLElement>(`.grid-tile[data-key="${key}"]`)!;
const at = (c: HTMLElement, key: string) => [Number(tileEl(c, key).dataset.x), Number(tileEl(c, key).dataset.y)];
const grip = (title: string) => screen.getByRole('button', { name: `Move or resize ${title}` });
const press = (el: HTMLElement, key: string, shiftKey = false) => fireEvent.keyDown(el, { key, shiftKey });
const said = (c: HTMLElement) => c.querySelector('[aria-live]')!.textContent ?? '';

/**
 * Give the grid a size, as jsdom lays nothing out: 1188 px wide with 12 px
 * gaps makes columns 88 px, so a column starts every 100 px; rows are 80 px
 * with 12 px gaps, so a row starts every 92 px. The grid's corner is (0, 0).
 */
function sizeGrid(c: HTMLElement) {
  Object.defineProperty(c.querySelector('.grid')!, 'clientWidth', { value: 1188, configurable: true });
}
/** The pointer that puts a tile taken at its corner plus (50, 50) with its corner on cell (x, y). */
const cell = (x: number, y: number) => ({ clientX: x * 100 + 50, clientY: y * 92 + 50 });

/** Take tile `key` by its title bar, 50 px into it. */
function take(c: HTMLElement, key: string) {
  fireEvent.pointerDown(tileEl(c, key).querySelector('.panel-head')!, { button: 0, clientX: 50, clientY: 50 });
}

describe('Grid', () => {
  it('shows the tiles at their places, with their sizes and content', () => {
    const { container } = show(grid([tile('a', 8, 5, 'Alpha', 0, 0), tile('b', 4, 3, 'Beta', 8, 0)]));
    expect(order(container)).toEqual(['a', 'b']);
    expect(tileEl(container, 'a').dataset.w).toBe('8');
    expect(tileEl(container, 'a').dataset.h).toBe('5');
    expect(at(container, 'b')).toEqual([8, 0]);
    expect(screen.getByText('Alpha body')).toBeTruthy();
    expect(tileEl(container, 'b').getAttribute('aria-label')).toBe('Beta');
  });

  it('places tiles that come without a place at the first free place', () => {
    const { container } = show(grid([tile('a', 8, 5, 'Alpha'), tile('b', 6, 3, 'Beta')]));
    expect(at(container, 'a')).toEqual([0, 0]);
    expect(at(container, 'b')).toEqual([0, 5]);
  });

  it("without 'on-layout it is fixed: no grips, no resize handles", () => {
    const { container } = show(grid(abc(), {}));
    expect(container.querySelector('.grid-grip')).toBeNull();
    expect(container.querySelector('.grid-resize')).toBeNull();
  });

  it('from the keyboard: down moves a tile under the next one; the drop sends the layout once', () => {
    const sent = captureSent();
    const { container } = show(grid(stacked()));
    press(grip('Alpha'), ' ');
    expect(grip('Alpha').getAttribute('aria-pressed')).toBe('true');
    press(grip('Alpha'), 'ArrowDown');
    expect(order(container)).toEqual(['b', 'c', 'a']);
    expect(at(container, 'a')).toEqual([0, 2]);
    expect(sent).toHaveLength(0);
    press(grip('Alpha'), 'Enter');
    expect(sent).toEqual([
      {
        type: 'event',
        h: 'r#on-layout',
        data: {
          layout: [
            ['b', 0, 0, 6, 2],
            ['c', 6, 0, 6, 4],
            ['a', 0, 2, 6, 2],
          ],
        },
      },
    ]);
    expect(said(container)).toContain('Alpha dropped, column 1, row 3');
  });

  it('from the keyboard: up takes the place of the tile above, left and right move a column', () => {
    captureSent();
    const { container } = show(grid(stacked()));
    press(grip('Beta'), ' ');
    press(grip('Beta'), 'ArrowUp');
    expect(at(container, 'b')).toEqual([0, 0]);
    expect(at(container, 'a')).toEqual([0, 2]);
    press(grip('Beta'), 'ArrowLeft');
    expect(at(container, 'b')).toEqual([0, 0]);
    press(grip('Beta'), 'Escape');
    press(grip('Alpha'), ' ');
    press(grip('Alpha'), 'ArrowRight');
    expect(at(container, 'a')).toEqual([1, 0]);
    expect(said(container)).toContain('Alpha: column 2, row 1');
  });

  it('Shift and the arrow keys resize, within the grid, pushing the tile below down', () => {
    const sent = captureSent();
    const { container } = show(grid([tile('a', 11, 2, 'Alpha', 0, 0), tile('b', 4, 2, 'Beta', 0, 2)]));
    press(grip('Alpha'), ' ');
    press(grip('Alpha'), 'ArrowRight', true);
    press(grip('Alpha'), 'ArrowRight', true);
    press(grip('Alpha'), 'ArrowDown', true);
    expect(tileEl(container, 'a').dataset.w).toBe('12');
    expect(tileEl(container, 'a').dataset.h).toBe('3');
    expect(at(container, 'b')).toEqual([0, 3]);
    press(grip('Alpha'), ' ');
    expect(sent[0].data).toEqual({
      layout: [
        ['a', 0, 0, 12, 3],
        ['b', 0, 3, 4, 2],
      ],
    });
  });

  it('Escape puts the tile back and sends nothing', () => {
    const sent = captureSent();
    const { container } = show(grid(stacked()));
    press(grip('Alpha'), ' ');
    press(grip('Alpha'), 'ArrowDown');
    press(grip('Alpha'), 'Escape');
    expect(order(container)).toEqual(['a', 'c', 'b']);
    expect(at(container, 'a')).toEqual([0, 0]);
    expect(sent).toHaveLength(0);
    expect(grip('Alpha').getAttribute('aria-pressed')).toBe('false');
  });

  it('a drop that changes nothing sends nothing', () => {
    const sent = captureSent();
    show(grid(abc()));
    press(grip('Alpha'), ' ');
    press(grip('Alpha'), ' ');
    expect(sent).toHaveLength(0);
  });

  it('a moved tile keeps its elements: it is not remounted', () => {
    captureSent();
    show(grid(stacked()));
    const body = screen.getByText('Alpha body');
    press(grip('Alpha'), ' ');
    press(grip('Alpha'), 'ArrowDown');
    press(grip('Alpha'), ' ');
    expect(screen.getByText('Alpha body')).toBe(body);
  });

  it("keeps the layout it sent until Eta's changes, then shows Eta's", () => {
    captureSent();
    const [node, setNode] = createSignal(grid(stacked()));
    const { container } = render(() => <Grid node={node()} child={(c) => <NodeView node={c} />} />);
    press(grip('Alpha'), ' ');
    press(grip('Alpha'), 'ArrowDown');
    press(grip('Alpha'), ' ');
    // Eta re-renders before it has the new layout: the page keeps its own.
    setNode(grid(stacked()));
    expect(order(container)).toEqual(['b', 'c', 'a']);
    // Eta has it.
    setNode(grid([tile('b', 6, 2, 'Beta', 0, 0), tile('c', 6, 4, 'Gamma', 6, 0), tile('a', 6, 2, 'Alpha', 0, 2)]));
    expect(order(container)).toEqual(['b', 'c', 'a']);
    // Eta resets it.
    setNode(grid(stacked()));
    expect(order(container)).toEqual(['a', 'c', 'b']);
  });

  it('dragging by the title bar onto the lower half of a tile puts it under that tile; one event on drop', () => {
    const sent = captureSent();
    const { container } = show(grid(abc()));
    sizeGrid(container);
    take(container, 'a');
    fireEvent.pointerMove(window, cell(4, 1));
    expect(tileEl(container, 'a').classList.contains('lifted')).toBe(true);
    expect(container.querySelector('.grid-placeholder')).not.toBeNull();
    expect(at(container, 'a')).toEqual([4, 2]);
    expect(at(container, 'b')).toEqual([4, 0]);
    expect(sent).toHaveLength(0);
    fireEvent.pointerUp(window, cell(4, 1));
    expect(sent).toHaveLength(1);
    expect(sent[0].data!.layout).toEqual([
      ['b', 4, 0, 4, 2],
      ['c', 8, 0, 4, 2],
      ['a', 4, 2, 4, 2],
    ]);
    expect(tileEl(container, 'a').classList.contains('lifted')).toBe(false);
    expect(container.querySelector('.grid-placeholder')).toBeNull();
  });

  it('dragging onto the upper half of a tile puts it there and moves that tile down', () => {
    const sent = captureSent();
    const { container } = show(grid(abc()));
    sizeGrid(container);
    take(container, 'a');
    fireEvent.pointerMove(window, cell(4, 0));
    expect(at(container, 'a')).toEqual([4, 0]);
    expect(at(container, 'b')).toEqual([4, 2]);
    fireEvent.pointerUp(window, cell(4, 0));
    expect((sent[0].data!.layout as unknown[][]).map((e) => e[0])).toEqual(['a', 'c', 'b']);
  });

  it('Escape during a drag puts the tile back', () => {
    const sent = captureSent();
    const { container } = show(grid(abc()));
    sizeGrid(container);
    take(container, 'a');
    fireEvent.pointerMove(window, cell(4, 1));
    fireEvent.keyDown(window, { key: 'Escape' });
    expect(order(container)).toEqual(['a', 'b', 'c']);
    expect(at(container, 'a')).toEqual([0, 0]);
    fireEvent.pointerUp(window, cell(4, 1));
    expect(sent).toHaveLength(0);
  });

  it('a press without a drag, or on the body, moves nothing', () => {
    const sent = captureSent();
    const { container } = show(grid(abc()));
    sizeGrid(container);
    take(container, 'a');
    fireEvent.pointerMove(window, { clientX: 52, clientY: 51 });
    fireEvent.pointerUp(window, { clientX: 52, clientY: 51 });
    fireEvent.pointerDown(screen.getByText('Alpha body'), { button: 0, clientX: 50, clientY: 50 });
    fireEvent.pointerMove(window, cell(4, 1));
    fireEvent.pointerUp(window, cell(4, 1));
    expect(order(container)).toEqual(['a', 'b', 'c']);
    expect(container.querySelector('.lifted')).toBeNull();
    expect(sent).toHaveLength(0);
  });
});
