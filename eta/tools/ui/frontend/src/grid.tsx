/**
 * ui:grid: tiles the user moves and resizes (std/ui/grid.eta).
 *
 * All of the dragging happens here. Eta hears once per finished move or
 * resize, through 'on-layout, with the new layout [[key, x, y, w, h], ...].
 * Until Eta renders a changed layout the page keeps showing the one it sent,
 * so a dropped tile does not jump back while Eta catches up.
 *
 * - A tile is dragged by its child's title bar (.panel-head) or by its grip,
 *   and goes where it is dropped: under, beside or above another tile. While
 *   it is dragged it is see-through and follows the pointer; a placeholder
 *   shows the cells it will take, and the other tiles move out of the way
 *   (gridModel.ts has the rules).
 * - Its bottom-right corner resizes it, in whole columns and rows.
 * - From the keyboard: Space or Enter on the grip picks the tile up, the
 *   left and right arrows move it a column, up and down move it past the
 *   next tile, Shift and the arrow keys resize it, Space or Enter drops it,
 *   Escape puts it back. Each step is announced.
 * - Tiles are keyed, so moving one moves its elements: a chart keeps its
 *   zoom, an input its text.
 * - Without 'on-layout the grid is fixed: no grips and no handles.
 * - In a narrow window (below 720 px) the tiles stack in one column (CSS),
 *   in reading order; dropping a tile on another's upper half puts it
 *   before that tile, on its lower half after it.
 */

import { For, Show, batch, createEffect, createMemo, createSignal, on, onCleanup } from 'solid-js';
import type { JSX } from 'solid-js';
import GripHorizontal from 'lucide-solid/icons/grip-horizontal';
import type { UiNode } from './model';
import { emitHandler, isHandler } from './model';
import type { Item } from './gridModel';
import {
  cellFromPixels,
  columnWidth,
  columnsOf,
  itemsOf,
  keyOf,
  labelOf,
  layoutKey,
  moveTo,
  nudge,
  resizeTo,
  rowHeightOf,
  sameLayout,
  spanFromPixels,
  wireLayout,
} from './gridModel';

/** How far the pointer moves before a press becomes a drag. */
export const DRAG_THRESHOLD_PX = 4;
const FLIP_MS = 180;

const reducedMotion = () =>
  typeof matchMedia !== 'undefined' && matchMedia('(prefers-reduced-motion: reduce)').matches;

/** The width below which theme.css stacks the tiles in one column. */
const narrow = () => typeof matchMedia !== 'undefined' && matchMedia('(max-width: 720px)').matches;

type Drag = {
  key: string;
  mode: 'move' | 'resize';
  startX: number;
  startY: number;
  x: number;
  y: number;
  /** Where in the tile it was taken (move). */
  offX: number;
  offY: number;
  /** The tile's size in pixels when taken. */
  width: number;
  height: number;
  started: boolean;
  /** The layout when the drag began: each step is worked out from it. */
  base: Item[];
  /** Where the tile was last aimed, so the layout changes only when that does. */
  aim: string | null;
};

let gridCount = 0;

export function Grid(props: { node: UiNode; child: (n: UiNode) => JSX.Element }) {
  const helpId = `grid-help-${++gridCount}`;
  let gridEl: HTMLDivElement | undefined;
  let wrapEl: HTMLDivElement | undefined;

  const columns = () => columnsOf(props.node);
  const rowHeight = () => rowHeightOf(props.node);
  const editable = () => isHandler(props.node.p['on-layout']);
  const serverItems = createMemo(() => itemsOf(props.node));
  const serverKey = createMemo(() => layoutKey(serverItems()));
  const tiles = createMemo(() => new Map(props.node.c.filter((t) => t.t === 'tile').map((t) => [keyOf(t), t])));

  /** What was sent, until Eta renders a layout other than the one it had then. */
  const [pending, setPending] = createSignal<{ items: Item[]; base: string } | null>(null);
  /** The layout while a tile is being moved or resized. */
  const [preview, setPreview] = createSignal<Item[] | null>(null);
  const [drag, setDrag] = createSignal<Drag | null>(null);
  const [picked, setPicked] = createSignal<string | null>(null);
  const [said, setSaid] = createSignal('');

  createEffect(
    on(serverKey, (k) => {
      const p = pending();
      if (p && k !== p.base) setPending(null);
    }),
  );

  const settled = () => pending()?.items ?? serverItems();
  const shown = () => preview() ?? settled();
  const keys = createMemo(() => shown().map((it) => it.key), undefined, {
    equals: (a, b) => a.length === b.length && a.every((k, i) => k === b[i]),
  });
  const itemOf = (key: string) => shown().find((it) => it.key === key);
  const label = (key: string) => {
    const t = tiles().get(key);
    return t ? labelOf(t) : key;
  };
  const place = (key: string) => placeIn(shown(), key);
  const size = (key: string) => {
    const it = itemOf(key);
    return it ? `${it.w} columns by ${it.h} rows` : '';
  };

  const tileEls = () =>
    gridEl ? Array.from(gridEl.children).filter((el): el is HTMLElement => el instanceof HTMLElement && el.classList.contains('grid-tile')) : [];

  /** Change the layout, sliding the other tiles from where they were (FLIP). */
  const flip = (change: () => void) => {
    const animate = !reducedMotion() && typeof Element !== 'undefined' && typeof Element.prototype.animate === 'function';
    const before = new Map<HTMLElement, DOMRect>();
    if (animate) for (const el of tileEls()) if (!el.classList.contains('lifted')) before.set(el, el.getBoundingClientRect());
    change();
    if (!animate) return;
    for (const [el, r0] of before) {
      const r1 = el.getBoundingClientRect();
      const dx = r0.left - r1.left;
      const dy = r0.top - r1.top;
      if (dx !== 0 || dy !== 0) {
        el.animate([{ transform: `translate(${dx}px, ${dy}px)` }, { transform: 'none' }], {
          duration: FLIP_MS,
          easing: 'cubic-bezier(0.2, 0.8, 0.2, 1)',
        });
      }
    }
  };

  /** Send `items` if they differ from what is shown when settled. */
  const commit = (items: Item[]) => {
    const h = props.node.p['on-layout'];
    batch(() => {
      if (!sameLayout(items, settled()) && isHandler(h)) {
        setPending({ items, base: serverKey() });
        emitHandler(h, { layout: wireLayout(items) });
      }
      setPreview(null);
    });
  };

  const cancel = () => {
    flip(() => setPreview(null));
  };

  // ---------------------------------------------------------------- pointer

  const stopListening = () => {
    window.removeEventListener('pointermove', onMove);
    window.removeEventListener('pointerup', onUp);
    window.removeEventListener('pointercancel', onCancel);
    window.removeEventListener('keydown', onEscape, true);
  };
  onCleanup(stopListening);

  const begin = (ev: PointerEvent, key: string, mode: Drag['mode']) => {
    const el = (ev.currentTarget as HTMLElement).closest<HTMLElement>('.grid-tile');
    if (!el) return;
    const r = el.getBoundingClientRect();
    setDrag({
      key,
      mode,
      startX: ev.clientX,
      startY: ev.clientY,
      x: ev.clientX,
      y: ev.clientY,
      offX: ev.clientX - r.left,
      offY: ev.clientY - r.top,
      width: r.width,
      height: r.height,
      started: false,
      base: settled(),
      aim: null,
    });
    window.addEventListener('pointermove', onMove);
    window.addEventListener('pointerup', onUp);
    window.addEventListener('pointercancel', onCancel);
    window.addEventListener('keydown', onEscape, true);
  };

  /** A press on a tile: a drag when it is on the title bar, not on a control there. */
  const onTileDown = (ev: PointerEvent, key: string) => {
    if (!editable() || ev.button !== 0 || picked()) return;
    const target = ev.target as HTMLElement;
    const head = target.closest('.panel-head');
    if (!head || !(ev.currentTarget as HTMLElement).contains(head)) return;
    if (target.closest('button, input, select, textarea, a')) return;
    ev.preventDefault();
    begin(ev, key, 'move');
  };

  const onGripDown = (ev: PointerEvent, key: string) => {
    if (!editable() || ev.button !== 0 || picked()) return;
    ev.stopPropagation();
    begin(ev, key, 'move');
  };

  const onResizeDown = (ev: PointerEvent, key: string) => {
    if (!editable() || ev.button !== 0 || picked()) return;
    ev.preventDefault();
    ev.stopPropagation();
    begin(ev, key, 'resize');
  };

  const onMove = (ev: PointerEvent) => {
    const d = drag();
    if (!d) return;
    const moved = Math.hypot(ev.clientX - d.startX, ev.clientY - d.startY) >= DRAG_THRESHOLD_PX;
    if (!d.started && !moved) return;
    if (!d.started) {
      setPreview(settled());
      setSaid(`${label(d.key)} picked up, ${place(d.key)}.`);
    }
    const next = { ...d, started: true, x: ev.clientX, y: ev.clientY };
    if (d.mode === 'move') {
      const aim = narrow() ? aimByTile(ev, d) : aimByCell(ev, d);
      if (aim && aim.id !== d.aim) {
        next.aim = aim.id;
        flip(() => setPreview(moveTo(d.base, d.key, aim.x, aim.y, columns())));
      }
    } else if (gridEl) {
      const { gap, rowGap } = gaps();
      const w = spanFromPixels(d.width + ev.clientX - d.startX, columnWidth(gridEl.clientWidth, columns(), gap), gap);
      const h = spanFromPixels(d.height + ev.clientY - d.startY, rowHeight(), rowGap);
      const items = preview() ?? settled();
      const it = items.find((x) => x.key === d.key);
      if (it && (it.w !== w || it.h !== h)) flip(() => setPreview(resizeTo(d.base, d.key, w, h, columns())));
    }
    setDrag(next);
  };

  const gaps = () => {
    const cs = gridEl ? getComputedStyle(gridEl) : null;
    const gap = parseFloat(cs?.columnGap ?? '') || 12;
    return { gap, rowGap: parseFloat(cs?.rowGap ?? '') || gap };
  };

  /** The cell under the dragged tile's top-left corner. */
  const aimByCell = (ev: PointerEvent, d: Drag) => {
    if (!gridEl) return null;
    const r = gridEl.getBoundingClientRect();
    const { gap, rowGap } = gaps();
    const x = cellFromPixels(ev.clientX - d.offX - r.left, columnWidth(gridEl.clientWidth, columns(), gap), gap);
    const y = cellFromPixels(ev.clientY - d.offY - r.top, rowHeight(), rowGap);
    return { id: `${x},${y}`, x, y };
  };

  /** One column: before the tile under the pointer, or after it when the pointer is on its lower half. */
  const aimByTile = (ev: PointerEvent, d: Drag) => {
    const over = tileEls().find((el) => {
      if (el.classList.contains('lifted')) return false;
      const r = el.getBoundingClientRect();
      return ev.clientX >= r.left && ev.clientX < r.right && ev.clientY >= r.top && ev.clientY < r.bottom;
    });
    const target = over && d.base.find((it) => it.key === over.dataset.key && it.key !== d.key);
    if (!over || !target) return null;
    const r = over.getBoundingClientRect();
    const after = ev.clientY >= r.top + r.height / 2;
    return { id: `${target.key}${after ? ' after' : ' before'}`, x: target.x, y: after ? target.y + target.h : target.y };
  };

  const onUp = () => {
    const d = drag();
    stopListening();
    setDrag(null);
    if (!d || !d.started) return;
    const items = preview() ?? settled();
    setSaid(d.mode === 'move' ? `${label(d.key)} dropped, ${placeIn(items, d.key)}.` : `${label(d.key)} resized to ${sizeIn(items, d.key)}.`);
    commit(items);
  };

  const onCancel = () => {
    const d = drag();
    stopListening();
    setDrag(null);
    if (d?.started) {
      setSaid(`${label(d.key)} put back.`);
      cancel();
    }
  };

  const onEscape = (ev: KeyboardEvent) => {
    if (ev.key !== 'Escape') return;
    ev.preventDefault();
    ev.stopPropagation();
    onCancel();
  };

  const placeIn = (items: Item[], key: string) => {
    const it = items.find((x) => x.key === key);
    return it ? `column ${it.x + 1}, row ${it.y + 1}` : '';
  };
  const sizeIn = (items: Item[], key: string) => {
    const it = items.find((x) => x.key === key);
    return it ? `${it.w} columns by ${it.h} rows` : '';
  };

  // --------------------------------------------------------------- keyboard

  const grip = (key: string) => tileEls().find((el) => el.dataset.key === key)?.querySelector<HTMLButtonElement>('.grid-grip');
  const refocus = (key: string) => queueMicrotask(() => grip(key)?.focus());

  const onGripKey = (ev: KeyboardEvent, key: string) => {
    if (!editable() || drag()) return;
    if (picked() !== null && picked() !== key) return;
    const k = ev.key;
    if (k === ' ' || k === 'Enter') {
      ev.preventDefault();
      if (picked() !== key) {
        setPicked(key);
        setPreview(settled());
        setSaid(`${label(key)} picked up, ${place(key)}. Arrow keys move it, Shift and the arrow keys resize it, Space drops it, Escape puts it back.`);
      } else {
        const items = shown();
        setPicked(null);
        setSaid(`${label(key)} dropped, ${placeIn(items, key)}, ${sizeIn(items, key)}.`);
        commit(items);
        refocus(key);
      }
      return;
    }
    if (picked() !== key) return;
    if (k === 'Escape') {
      ev.preventDefault();
      setPicked(null);
      setSaid(`${label(key)} put back.`);
      cancel();
      refocus(key);
      return;
    }
    const arrows: Record<string, [number, number]> = { ArrowLeft: [-1, 0], ArrowRight: [1, 0], ArrowUp: [0, -1], ArrowDown: [0, 1] };
    const step = arrows[k];
    if (!step) return;
    ev.preventDefault();
    const items = shown();
    const it = items.find((x) => x.key === key);
    if (!it) return;
    if (ev.shiftKey) {
      flip(() => setPreview(resizeTo(items, key, it.w + step[0], it.h + step[1], columns())));
      setSaid(`${label(key)}: ${size(key)}.`);
    } else {
      const next = nudge(items, key, step[0], step[1], columns());
      if (next === items) return;
      flip(() => setPreview(next));
      setSaid(`${label(key)}: ${place(key)}.`);
    }
    refocus(key);
  };

  // ----------------------------------------------------------------- render

  const span = (key: string): JSX.CSSProperties => {
    const it = itemOf(key);
    return it
      ? { 'grid-column': `${it.x + 1} / span ${Math.min(it.w, columns())}`, 'grid-row': `${it.y + 1} / span ${it.h}` }
      : {};
  };

  const lifted = (key: string) => {
    const d = drag();
    return d !== null && d.key === key && d.started && d.mode === 'move';
  };

  const tileStyle = (key: string): JSX.CSSProperties => {
    const d = drag();
    if (!d || !lifted(key)) return span(key);
    // Placed in the wrapper, not the window: an ancestor with a transform
    // or containment would move a fixed element.
    const r = wrapEl?.getBoundingClientRect();
    return {
      position: 'absolute',
      left: `${d.x - d.offX - (r?.left ?? 0)}px`,
      top: `${d.y - d.offY - (r?.top ?? 0)}px`,
      width: `${d.width}px`,
      height: `${d.height}px`,
    };
  };

  return (
    <div class="grid-wrap" ref={wrapEl}>
      <div
        ref={gridEl}
        class={`grid${editable() ? ' editable' : ''}${drag()?.started ? ' dragging' : ''}`}
        role="list"
        style={{ 'grid-template-columns': `repeat(${columns()}, minmax(0, 1fr))`, 'grid-auto-rows': `${rowHeight()}px` }}
      >
        <For each={keys()}>
          {(key) => (
            <>
              <Show when={lifted(key)}>
                <div class="grid-placeholder" style={span(key)} aria-hidden="true" />
              </Show>
              <div
                class={`grid-tile${lifted(key) ? ' lifted' : ''}${picked() === key ? ' picked' : ''}${drag()?.key === key && drag()?.mode === 'resize' && drag()?.started ? ' resizing' : ''}`}
                data-key={key}
                data-x={itemOf(key)?.x}
                data-y={itemOf(key)?.y}
                data-w={itemOf(key)?.w}
                data-h={itemOf(key)?.h}
                role="listitem"
                aria-label={label(key)}
                style={tileStyle(key)}
                onPointerDown={(ev) => onTileDown(ev, key)}
              >
                <Show when={editable()}>
                  <button
                    type="button"
                    class="grid-grip"
                    aria-label={`Move or resize ${label(key)}`}
                    aria-describedby={helpId}
                    aria-pressed={picked() === key}
                    onPointerDown={(ev) => onGripDown(ev, key)}
                    onKeyDown={(ev) => onGripKey(ev, key)}
                  >
                    <GripHorizontal size={14} aria-hidden="true" />
                  </button>
                </Show>
                <div class="grid-body">
                  <For each={tiles().get(key)?.c ?? []}>{(c) => props.child(c)}</For>
                </div>
                <Show when={editable()}>
                  <div class="grid-resize" aria-hidden="true" onPointerDown={(ev) => onResizeDown(ev, key)} />
                </Show>
              </div>
            </>
          )}
        </For>
      </div>
      <Show when={editable()}>
        <span id={helpId} class="sr-only">
          Space or Enter picks the tile up. Then the left and right arrows move it a column, the up and down arrows move it past
          the next tile, Shift and the arrow keys resize it, Space or Enter drops it, and Escape puts it back.
        </span>
        <div class="sr-only" aria-live="assertive">
          {said()}
        </div>
      </Show>
    </div>
  );
}
