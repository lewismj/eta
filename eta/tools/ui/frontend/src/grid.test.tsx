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

const tile = (key: string, w: number, h: number, title: string) =>
  n('tile', { key, w, h }, [n('panel', { title }, [n('text', { text: `${title} body` }, [], `r/${key}/0/0`)], `r/${key}/0`)], `r/${key}`);

const grid = (tiles: UiNode[], p: Record<string, unknown> = { 'on-layout': { $h: 'r#on-layout' } }) =>
  n('grid', { columns: 12, 'row-height': 80, ...p }, tiles, 'r');

const abc = () => [tile('a', 4, 2, 'Alpha'), tile('b', 4, 2, 'Beta'), tile('c', 4, 2, 'Gamma')];

const show = (g: UiNode) => render(() => <Grid node={g} child={(c) => <NodeView node={c} />} />);
const order = (c: HTMLElement) => Array.from(c.querySelectorAll<HTMLElement>('.grid-tile')).map((el) => el.dataset.key);
const tileEl = (c: HTMLElement, key: string) => c.querySelector<HTMLElement>(`.grid-tile[data-key="${key}"]`)!;
const grip = (title: string) => screen.getByRole('button', { name: `Move or resize ${title}` });
const press = (el: HTMLElement, key: string, shiftKey = false) => fireEvent.keyDown(el, { key, shiftKey });

/** Lay the tiles out side by side, 100 px each, for hit testing. */
function placeTiles(c: HTMLElement) {
  ['a', 'b', 'c'].forEach((k, i) => {
    tileEl(c, k).getBoundingClientRect = () =>
      ({ left: i * 100, right: i * 100 + 100, top: 0, bottom: 100, width: 100, height: 100, x: i * 100, y: 0 }) as DOMRect;
  });
}

describe('Grid', () => {
  it('shows the tiles in order, with their sizes and content', () => {
    const { container } = show(grid([tile('a', 8, 5, 'Alpha'), tile('b', 4, 3, 'Beta')]));
    expect(order(container)).toEqual(['a', 'b']);
    expect(tileEl(container, 'a').dataset.w).toBe('8');
    expect(tileEl(container, 'a').dataset.h).toBe('5');
    expect(screen.getByText('Alpha body')).toBeTruthy();
    expect(tileEl(container, 'b').getAttribute('aria-label')).toBe('Beta');
  });

  it("without 'on-layout it is fixed: no grips, no resize handles", () => {
    const { container } = show(grid(abc(), {}));
    expect(container.querySelector('.grid-grip')).toBeNull();
    expect(container.querySelector('.grid-resize')).toBeNull();
  });

  it('from the keyboard: pick up, move, drop sends the layout once', () => {
    const sent = captureSent();
    const { container } = show(grid(abc()));
    press(grip('Alpha'), ' ');
    expect(grip('Alpha').getAttribute('aria-pressed')).toBe('true');
    press(grip('Alpha'), 'ArrowRight');
    expect(order(container)).toEqual(['b', 'a', 'c']);
    expect(sent).toHaveLength(0);
    press(grip('Alpha'), 'Enter');
    expect(sent).toEqual([
      {
        type: 'event',
        h: 'r#on-layout',
        data: {
          layout: [
            ['b', 4, 2],
            ['a', 4, 2],
            ['c', 4, 2],
          ],
        },
      },
    ]);
    expect(container.querySelector('[aria-live]')!.textContent).toContain('Alpha dropped, position 2 of 3');
  });

  it('Shift and the arrow keys resize, within the grid', () => {
    const sent = captureSent();
    const { container } = show(grid([tile('a', 11, 2, 'Alpha'), tile('b', 4, 2, 'Beta')]));
    press(grip('Alpha'), ' ');
    press(grip('Alpha'), 'ArrowRight', true);
    press(grip('Alpha'), 'ArrowRight', true);
    press(grip('Alpha'), 'ArrowDown', true);
    expect(tileEl(container, 'a').dataset.w).toBe('12');
    expect(tileEl(container, 'a').dataset.h).toBe('3');
    press(grip('Alpha'), ' ');
    expect(sent[0].data).toEqual({
      layout: [
        ['a', 12, 3],
        ['b', 4, 2],
      ],
    });
  });

  it('Escape puts the tile back and sends nothing', () => {
    const sent = captureSent();
    const { container } = show(grid(abc()));
    press(grip('Alpha'), ' ');
    press(grip('Alpha'), 'ArrowRight');
    press(grip('Alpha'), 'Escape');
    expect(order(container)).toEqual(['a', 'b', 'c']);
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
    show(grid(abc()));
    const body = screen.getByText('Alpha body');
    press(grip('Alpha'), ' ');
    press(grip('Alpha'), 'ArrowRight');
    press(grip('Alpha'), ' ');
    expect(screen.getByText('Alpha body')).toBe(body);
  });

  it("keeps the layout it sent until Eta's changes, then shows Eta's", () => {
    captureSent();
    const [node, setNode] = createSignal(grid(abc()));
    const { container } = render(() => <Grid node={node()} child={(c) => <NodeView node={c} />} />);
    press(grip('Alpha'), ' ');
    press(grip('Alpha'), 'ArrowRight');
    press(grip('Alpha'), ' ');
    // Eta re-renders before it has the new layout: the page keeps its own.
    setNode(grid(abc()));
    expect(order(container)).toEqual(['b', 'a', 'c']);
    // Eta has it.
    const [a, b, c] = abc();
    setNode(grid([b, a, c]));
    expect(order(container)).toEqual(['b', 'a', 'c']);
    // Eta resets it.
    setNode(grid(abc()));
    expect(order(container)).toEqual(['a', 'b', 'c']);
  });

  it('dragging by the title bar: see-through tile, placeholder, others make room; one event on drop', () => {
    const sent = captureSent();
    const { container } = show(grid(abc()));
    placeTiles(container);
    const head = tileEl(container, 'a').querySelector('.panel-head')!;
    fireEvent.pointerDown(head, { button: 0, clientX: 50, clientY: 50 });
    fireEvent.pointerMove(window, { clientX: 150, clientY: 50 });
    expect(tileEl(container, 'a').classList.contains('lifted')).toBe(true);
    expect(container.querySelector('.grid-placeholder')).not.toBeNull();
    expect(order(container)).toEqual(['b', 'a', 'c']);
    expect(sent).toHaveLength(0);
    fireEvent.pointerMove(window, { clientX: 250, clientY: 50 });
    expect(order(container)).toEqual(['b', 'c', 'a']);
    fireEvent.pointerUp(window, { clientX: 250, clientY: 50 });
    expect(sent).toHaveLength(1);
    expect((sent[0].data!.layout as unknown[][]).map((e) => e[0])).toEqual(['b', 'c', 'a']);
    expect(tileEl(container, 'a').classList.contains('lifted')).toBe(false);
    expect(container.querySelector('.grid-placeholder')).toBeNull();
  });

  it('Escape during a drag puts the tile back', () => {
    const sent = captureSent();
    const { container } = show(grid(abc()));
    placeTiles(container);
    fireEvent.pointerDown(tileEl(container, 'a').querySelector('.panel-head')!, { button: 0, clientX: 50, clientY: 50 });
    fireEvent.pointerMove(window, { clientX: 150, clientY: 50 });
    fireEvent.keyDown(window, { key: 'Escape' });
    expect(order(container)).toEqual(['a', 'b', 'c']);
    fireEvent.pointerUp(window, { clientX: 150, clientY: 50 });
    expect(sent).toHaveLength(0);
  });

  it('a press without a drag, or on the body, moves nothing', () => {
    const sent = captureSent();
    const { container } = show(grid(abc()));
    placeTiles(container);
    fireEvent.pointerDown(tileEl(container, 'a').querySelector('.panel-head')!, { button: 0, clientX: 50, clientY: 50 });
    fireEvent.pointerMove(window, { clientX: 52, clientY: 51 });
    fireEvent.pointerUp(window, { clientX: 52, clientY: 51 });
    fireEvent.pointerDown(screen.getByText('Alpha body'), { button: 0, clientX: 50, clientY: 50 });
    fireEvent.pointerMove(window, { clientX: 250, clientY: 50 });
    fireEvent.pointerUp(window, { clientX: 250, clientY: 50 });
    expect(order(container)).toEqual(['a', 'b', 'c']);
    expect(container.querySelector('.lifted')).toBeNull();
    expect(sent).toHaveLength(0);
  });
});
