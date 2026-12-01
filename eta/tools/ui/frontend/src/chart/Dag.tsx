/**
 * Causal DAG view (SVG).
 *
 * Crisp at any DPI, accessible, and styled only through theme tokens
 * (--dag-*, --surface-*, --text-*, --accent), so a theme change restyles it
 * with the rest of the app. Weighted edges are coloured by sign and sized by
 * strength, with a slow flow animation along them. When node values change
 * (an intervention), a pulse travels from the changed nodes downstream,
 * column by column, and each changed node briefly shows its move.
 * Hovering a node focuses every directed path through it.
 *
 * Editing (each only when Eta passes the handler):
 *   'on-select   click a node                       → { id }
 *   'on-edge     click an edge                      → { from, to, kind }
 *   'on-connect  drag from one node onto another    → { from, to }
 * When the graph changes, nodes glide to their new places and edges follow.
 * Nodes can carry a 'mark (conditioned, intervened) and a 'badge; edges a
 * 'kind (directed, undirected, bidirected) and a 'tone (open, blocked,
 * causal, removed, muted) for showing paths.
 */

import { For, Show, createEffect, createMemo, createSignal, on, onCleanup, onMount } from 'solid-js';
import type { UiNode } from '../model';
import { emitHandler, isHandler } from '../model';
import { formatNumber } from '../format';
import { InfoButton, hasInfo } from '../info';
import {
  DagEdge, DagLayout, DagNode, Point, arrowHead, cascade, edgeSign, edgeWidth, flowSeconds, focusSet, layoutDag,
  layoutEdge, maxAbsWeight, numericValues, parseDag, parents, rankNodes, tweenPositions, validateDag,
} from './dagModel';

const STEP_MS = 230;
const MOVE_MS = 420;
const DRAG_PX = 5;
// Placeholders read by an item for one tick while it is being removed.
const ORIGIN = { x: 0, y: 0 };
const GONE_NODE: DagNode = {
  id: '', label: '', value: null, format: 'num', group: '', note: '', x: null, y: null, mark: '', badge: '',
};
const GONE_EDGE: DagEdge = {
  key: '', from: '', to: '', weight: null, label: '', format: 'num', kind: 'directed', tone: '',
};
const NO_GEOMETRY = { d: '', mid: ORIGIN, end: ORIGIN, endDir: ORIGIN, start: ORIGIN, startDir: ORIGIN };
const PULSE_MS = 900;
const DELTA_MS = 2600;

const reducedMotion = () =>
  typeof matchMedia !== 'undefined' && matchMedia('(prefers-reduced-motion: reduce)').matches;

const pct = (x: number) => `${x >= 0 ? '▲' : '▼'} ${Math.abs(x * 100).toFixed(Math.abs(x) < 0.1 ? 1 : 0)}%`;

const samePositions = (a: Map<string, Point>, b: Map<string, Point>) =>
  a.size === b.size && [...b].every(([id, q]) => {
    const p = a.get(id);
    return !!p && Math.abs(p.x - q.x) < 0.5 && Math.abs(p.y - q.y) < 0.5;
  });

export function Dag(props: { node: UiNode }) {
  let area!: HTMLDivElement;
  const spec = createMemo(() => parseDag(props.node.p as Record<string, unknown>));
  const problem = createMemo(() => validateDag(spec()));
  const ranks = createMemo(() => (problem() ? new Map<string, number>() : rankNodes(spec())));
  const [size, setSize] = createSignal({ w: 0, h: 0 });
  const layout = createMemo<DagLayout | null>(() => {
    const s = size();
    return problem() || s.w < 40 || s.h < 40 ? null : layoutDag(spec(), ranks(), s.w, s.h);
  });
  const byId = createMemo(() => new Map(spec().nodes.map((n) => [n.id, n])));
  const byKey = createMemo(() => new Map(spec().edges.map((e) => [e.key, e])));
  // Iterate over ids (strings) so DOM elements persist across renders.
  const nodeIds = createMemo(() => spec().nodes.map((n) => n.id), undefined, { equals: sameList });
  const edgeKeys = createMemo(() => spec().edges.map((e) => e.key), undefined, { equals: sameList });
  const maxW = createMemo(() => maxAbsWeight(spec().edges));
  const ins = createMemo(() => parents(spec()));

  // Positions on screen: they glide to a new layout rather than jump.
  const [shown, setShown] = createSignal<Map<string, Point> | null>(null);
  let moveFrame = 0;
  let lastSize = { w: 0, h: 0 };
  createEffect(
    on(layout, (L) => {
      cancelAnimationFrame(moveFrame);
      if (!L) return setShown(null);
      const from = shown();
      const resized = size().w !== lastSize.w || size().h !== lastSize.h;
      lastSize = size();
      if (!from || resized || reducedMotion() || samePositions(from, L.pos)) return setShown(L.pos);
      const t0 = performance.now();
      const step = (now: number) => {
        const t = Math.min(1, (now - t0) / MOVE_MS);
        setShown(tweenPositions(from, L.pos, 1 - Math.pow(1 - t, 3)));
        if (t < 1) moveFrame = requestAnimationFrame(step);
      };
      moveFrame = requestAnimationFrame(step);
    }),
  );
  onCleanup(() => cancelAnimationFrame(moveFrame));
  const placed = createMemo<DagLayout | null>(() => {
    const L = layout();
    return L ? { ...L, pos: shown() ?? L.pos } : null;
  });

  // An edge being drawn from one node towards another (see on-connect).
  const [drag, setDrag] = createSignal<{ from: string; at: Point; moved: boolean; target: string | null } | null>(null);
  const [hover, setHover] = createSignal<string | null>(null);
  const focus = createMemo(() => {
    const h = hover();
    return h && byId().has(h) && !drag() ? focusSet(spec(), h) : null;
  });
  const [deltas, setDeltas] = createSignal<Map<string, number>>(new Map());

  const halos = new Map<string, SVGRectElement>();
  const surges = new Map<string, SVGPathElement>();
  let prev: Map<string, number> | null = null;
  let deltaTimer: ReturnType<typeof setTimeout> | undefined;

  const handlerOf = (name: string) => {
    const h = props.node.p[name];
    return isHandler(h) ? h : null;
  };
  const clickable = (id: string) => !!handlerOf('on-select') && (spec().selectable?.has(id) ?? true);
  const connectable = () => !!handlerOf('on-connect');
  const edgeClickable = () => !!handlerOf('on-edge');
  const select = (id: string) => {
    const h = handlerOf('on-select');
    if (h && clickable(id)) emitHandler(h, { id });
  };
  const chooseEdge = (e: DagEdge) => {
    const h = handlerOf('on-edge');
    if (h) emitHandler(h, { from: e.from, to: e.to, kind: e.kind });
  };

  // ---- drag from one node onto another to connect them ------------------
  let suppressClick = false;
  const local = (ev: PointerEvent): Point => {
    const r = area.getBoundingClientRect();
    return { x: ev.clientX - r.left, y: ev.clientY - r.top };
  };
  const nodeAt = (p: Point): string | null => {
    const L = placed();
    if (!L) return null;
    for (const [id, q] of L.pos) {
      if (Math.abs(p.x - q.x) <= L.nodeW / 2 + 4 && Math.abs(p.y - q.y) <= L.nodeH / 2 + 4) return id;
    }
    return null;
  };
  const onMove = (ev: PointerEvent) => {
    const d = drag();
    if (!d) return;
    const p = local(ev);
    const start = placed()?.pos.get(d.from) ?? p;
    const moved = d.moved || Math.hypot(p.x - start.x, p.y - start.y) > DRAG_PX + (placed()?.nodeH ?? 0) / 2;
    const over = nodeAt(p);
    setDrag({ from: d.from, at: p, moved, target: over && over !== d.from ? over : null });
  };
  const endDrag = () => {
    window.removeEventListener('pointermove', onMove);
    window.removeEventListener('pointerup', onUp);
    setDrag(null);
  };
  const onUp = (ev: PointerEvent) => {
    const d = drag();
    endDrag();
    if (!d || !d.moved) return;
    suppressClick = true;
    setTimeout(() => (suppressClick = false), 0);
    const target = nodeAt(local(ev));
    const h = handlerOf('on-connect');
    if (h && target && target !== d.from) emitHandler(h, { from: d.from, to: target });
  };
  const startDrag = (id: string, ev: PointerEvent) => {
    if (!connectable() || ev.button !== 0) return;
    setDrag({ from: id, at: local(ev), moved: false, target: null });
    window.addEventListener('pointermove', onMove);
    window.addEventListener('pointerup', onUp);
  };
  onCleanup(endDrag);

  onMount(() => {
    const ro = new ResizeObserver(([e]) => setSize({ w: e.contentRect.width, h: e.contentRect.height }));
    ro.observe(area);
    onCleanup(() => ro.disconnect());
  });
  onCleanup(() => clearTimeout(deltaTimer));

  createEffect(
    on(spec, (d) => {
      if (problem()) return;
      const now = numericValues(d);
      if (prev) {
        const c = cascade(prev, now, d, ranks(), STEP_MS);
        if (c.nodes.size > 0) {
          setDeltas(c.deltas);
          clearTimeout(deltaTimer);
          deltaTimer = setTimeout(() => setDeltas(new Map()), DELTA_MS);
          if (!reducedMotion()) {
            requestAnimationFrame(() => {
              for (const [id, delay] of c.nodes) {
                const el = halos.get(id);
                if (el && typeof el.animate === 'function') {
                  el.animate([{ opacity: 0 }, { opacity: 1, offset: 0.25 }, { opacity: 0 }], {
                    duration: PULSE_MS, delay, easing: 'ease-out',
                  });
                }
              }
              for (const [key, [delay, duration]] of c.edges) {
                const el = surges.get(key);
                if (el && typeof el.animate === 'function') {
                  el.animate(
                    [
                      { strokeDashoffset: 1.18, opacity: 1 },
                      { strokeDashoffset: 0, opacity: 1 },
                    ],
                    { duration, delay, easing: 'ease-in-out' },
                  );
                }
              }
            });
          }
        }
      }
      prev = now;
    }),
  );

  const title = () => (typeof props.node.p.title === 'string' ? props.node.p.title : '');
  const subtitle = () => (typeof props.node.p.subtitle === 'string' ? props.node.p.subtitle : '');
  const style = () => {
    const h = props.node.p.height;
    const f = props.node.p.flex;
    if (typeof h === 'number') return { height: `${h}px`, flex: 'none' };
    return { flex: typeof f === 'number' && f > 0 ? `${f} 1 0` : '1 1 0' };
  };

  const valueText = (id: string) => {
    const n = byId().get(id);
    if (!n || n.value === null) return n?.group === 'latent' ? 'latent' : '';
    return typeof n.value === 'number' ? formatNumber(n.value, n.format) : n.value;
  };

  const edgeText = (e: DagEdge) =>
    [e.label, e.weight !== null ? formatNumber(e.weight, e.format) : ''].filter(Boolean).join(' ');

  return (
    <section class="plot dag" style={style()} data-testid="dag">
      <Show when={title() || subtitle() || hasInfo(props.node.p)}>
        <header class="plot-head">
          <span class="plot-title">{title()}</span>
          <span class="plot-subtitle">{subtitle()}</span>
          <InfoButton id={props.node.id} title={title()} p={props.node.p as Record<string, unknown>} />
        </header>
      </Show>
      <Show when={!problem()} fallback={<div class="plot-fallback" role="alert">{problem()}</div>}>
        <div
          class={`plot-area dag-area${connectable() ? ' connectable' : ''}${drag()?.moved ? ' dragging' : ''}`}
          ref={area}
          onPointerLeave={() => setHover(null)}
        >
          <Show when={placed()}>
            {(L) => (
              <svg
                class={focus() ? 'dag-svg focusing' : 'dag-svg'}
                width={size().w}
                height={size().h}
                role="group"
                aria-label={title() || 'Causal graph'}
              >
                <g class="dag-edges">
                  <For each={edgeKeys()}>
                    {(key) => {
                      const e = () => byKey().get(key) ?? GONE_EDGE;
                      const geom = () => layoutEdge(e(), L()) ?? NO_GEOMETRY;
                      const flows = () => e().weight !== null || e().tone === 'open' || e().tone === 'causal';
                      onCleanup(() => surges.delete(key));
                      const cls = () =>
                        [
                          'dag-edge',
                          edgeSign(e()),
                          e().kind,
                          e().tone ? `tone-${e().tone}` : '',
                          spec().selectedEdge === key ? 'selected' : '',
                          edgeClickable() ? 'clickable' : '',
                          focus()?.edges.has(key) ? 'lit' : '',
                        ]
                          .filter(Boolean)
                          .join(' ');
                      return (
                        <g class={cls()} data-edge={key}>
                          <path class="dag-edge-base" d={geom().d} style={{ 'stroke-width': `${edgeWidth(e(), maxW())}px` }} />
                          <Show when={flows()}>
                            <path
                              class="dag-edge-flow"
                              d={geom().d}
                              style={{ 'animation-duration': `${flowSeconds(e(), maxW() || 1)}s` }}
                            />
                          </Show>
                          <path
                            class="dag-edge-surge"
                            d={geom().d}
                            pathLength="1"
                            ref={(el) => surges.set(key, el)}
                            style={{ 'stroke-width': `${edgeWidth(e(), maxW()) + 2}px` }}
                          />
                          <Show when={spec().arrows && e().kind !== 'undirected'}>
                            <path class="dag-arrow" d={arrowHead(geom().end, geom().endDir)} />
                          </Show>
                          <Show when={spec().arrows && e().kind === 'bidirected'}>
                            <path class="dag-arrow" d={arrowHead(geom().start, geom().startDir)} />
                          </Show>
                          <Show when={edgeText(e())}>
                            <text class="dag-edge-label" x={geom().mid.x} y={geom().mid.y - 6}>
                              {edgeText(e())}
                            </text>
                          </Show>
                          <Show when={edgeClickable()}>
                            <path
                              class="dag-edge-hit"
                              d={geom().d}
                              role="button"
                              aria-label={`Edge ${byId().get(e().from)?.label ?? e().from} to ${byId().get(e().to)?.label ?? e().to}`}
                              onClick={() => chooseEdge(e())}
                            />
                          </Show>
                        </g>
                      );
                    }}
                  </For>
                  <Show when={drag()?.moved ? drag() : null}>
                    {(d) => {
                      const from = () => L().pos.get(d().from) ?? ORIGIN;
                      const to = () => (d().target ? L().pos.get(d().target!) ?? d().at : d().at);
                      return (
                        <line
                          class={`dag-rubber${d().target ? ' on-target' : ''}`}
                          x1={from().x}
                          y1={from().y}
                          x2={to().x}
                          y2={to().y}
                        />
                      );
                    }}
                  </Show>
                </g>
                <g class="dag-nodes">
                  <For each={nodeIds()}>
                    {(id) => {
                      const n = () => byId().get(id) ?? GONE_NODE;
                      const p = () => L().pos.get(id) ?? ORIGIN;
                      const w = () => L().nodeW;
                      const h = () => L().nodeH;
                      const lines = () => L().lines.get(id) ?? [n().label];
                      const delta = () => deltas().get(id);
                      onCleanup(() => halos.delete(id));
                      const cls = () =>
                        [
                          'dag-node',
                          n().group,
                          n().mark ? `mark-${n().mark}` : '',
                          spec().selected === id ? 'selected' : '',
                          clickable(id) ? 'clickable' : '',
                          focus()?.nodes.has(id) ? 'lit' : '',
                          drag()?.target === id ? 'drop-target' : '',
                          drag()?.from === id && drag()?.moved ? 'drag-source' : '',
                        ]
                          .filter(Boolean)
                          .join(' ');
                      return (
                        <g
                          class={cls()}
                          data-node={id}
                          transform={`translate(${p().x},${p().y})`}
                          tabindex={clickable(id) ? 0 : undefined}
                          role={clickable(id) ? 'button' : undefined}
                          aria-pressed={clickable(id) ? spec().selected === id : undefined}
                          aria-label={`${n().label}${valueText(id) ? `: ${valueText(id)}` : ''}${n().mark ? ` (${n().mark})` : ''}`}
                          onPointerEnter={() => setHover(id)}
                          onPointerDown={(ev) => startDrag(id, ev)}
                          onClick={() => {
                            if (!suppressClick) select(id);
                          }}
                          onKeyDown={(ev) => {
                            if (ev.key === 'Enter' || ev.key === ' ') {
                              ev.preventDefault();
                              select(id);
                            }
                          }}
                        >
                          <rect
                            class="dag-halo"
                            ref={(el) => halos.set(id, el)}
                            x={-w() / 2 - 4}
                            y={-h() / 2 - 4}
                            width={w() + 8}
                            height={h() + 8}
                          />
                          <rect class="dag-box" x={-w() / 2} y={-h() / 2} width={w()} height={h()} />
                          <rect class="dag-ring" x={-w() / 2 + 3} y={-h() / 2 + 3} width={w() - 6} height={h() - 6} />
                          <rect class="dag-tag" x={-w() / 2} y={-h() / 2} width={3} height={h()} />
                          <text class="dag-label" y={lines().length > 1 ? -11 : -5}>
                            <For each={lines()}>
                              {(line, i) => (
                                <tspan x={0} dy={i() === 0 ? 0 : 12}>
                                  {line}
                                </tspan>
                              )}
                            </For>
                          </text>
                          <text class="dag-value num" y={lines().length > 1 ? 19 : 13}>
                            {valueText(id)}
                          </text>
                          <Show when={n().badge}>
                            <g class="dag-badge" transform={`translate(${-w() / 2 + 2},${-h() / 2 - 9})`}>
                              <rect x={0} y={-7} width={n().badge.length * 6.5 + 10} height={14} />
                              <text x={5} y={3.5}>
                                {n().badge}
                              </text>
                            </g>
                          </Show>
                          <Show when={delta() !== undefined}>
                            <text
                              class={`dag-delta ${delta()! >= 0 ? 'up' : 'down'}`}
                              x={w() / 2}
                              y={-h() / 2 - 6}
                            >
                              {pct(delta()!)}
                            </text>
                          </Show>
                        </g>
                      );
                    }}
                  </For>
                </g>
              </svg>
            )}
          </Show>
          <Show when={hover() && placed() && !drag()?.moved ? hover() : null}>
            {(id) => {
              const n = () => byId().get(id()) ?? GONE_NODE;
              const p = () => placed()?.pos.get(id()) ?? ORIGIN;
              const inbound = () =>
                (ins().get(id()) ?? []).map((from) => {
                  const e = byKey().get(`${from}->${id()}`) ?? GONE_EDGE;
                  return { from: byId().get(from)?.label ?? from, e };
                });
              return (
                <div
                  class="tooltip dag-tip"
                  role="tooltip"
                  style={{
                    left: `${p().x}px`,
                    top: `${p().y - (placed()?.nodeH ?? 0) / 2 - (n().badge ? 12 : 0)}px`,
                    transform: 'translate(-50%, calc(-100% - 10px))',
                  }}
                >
                  <div class="tooltip-title">{n().label}</div>
                  <Show when={valueText(id())}>
                    <div class="tooltip-row">
                      <span>Value</span>
                      <span class="num">{valueText(id())}</span>
                    </div>
                  </Show>
                  <For each={inbound()}>
                    {(r) => (
                      <div class="tooltip-row">
                        <span>← {r.from}</span>
                        <span class="num">{edgeText(r.e) || 'causes'}</span>
                      </div>
                    )}
                  </For>
                  <Show when={n().note}>
                    <div class="dag-tip-note">{n().note}</div>
                  </Show>
                </div>
              );
            }}
          </Show>
        </div>
      </Show>
    </section>
  );
}

function sameList(a: string[], b: string[]): boolean {
  return a.length === b.length && a.every((x, i) => x === b[i]);
}
