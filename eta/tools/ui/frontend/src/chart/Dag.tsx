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
 */

import { For, Show, createEffect, createMemo, createSignal, on, onCleanup, onMount } from 'solid-js';
import type { UiNode } from '../model';
import { emitHandler, isHandler } from '../model';
import { formatNumber } from '../format';
import { InfoButton, hasInfo } from '../info';
import {
  DagEdge, DagLayout, DagNode, cascade, edgeGeometry, edgeSign, edgeWidth, flowSeconds, focusSet, layoutDag, maxAbsWeight,
  numericValues, parseDag, parents, rankNodes, validateDag,
} from './dagModel';

const STEP_MS = 230;
// Placeholders read by an item for one tick while it is being removed.
const ORIGIN = { x: 0, y: 0 };
const GONE_NODE: DagNode = { id: '', label: '', value: null, format: 'num', group: '', note: '' };
const GONE_EDGE: DagEdge = { key: '', from: '', to: '', weight: null, label: '', format: 'num' };
const PULSE_MS = 900;
const DELTA_MS = 2600;

const reducedMotion = () =>
  typeof matchMedia !== 'undefined' && matchMedia('(prefers-reduced-motion: reduce)').matches;

const pct = (x: number) => `${x >= 0 ? '▲' : '▼'} ${Math.abs(x * 100).toFixed(Math.abs(x) < 0.1 ? 1 : 0)}%`;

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

  const [hover, setHover] = createSignal<string | null>(null);
  const focus = createMemo(() => {
    const h = hover();
    return h && byId().has(h) ? focusSet(spec(), h) : null;
  });
  const [deltas, setDeltas] = createSignal<Map<string, number>>(new Map());

  const halos = new Map<string, SVGRectElement>();
  const surges = new Map<string, SVGPathElement>();
  let prev: Map<string, number> | null = null;
  let deltaTimer: ReturnType<typeof setTimeout> | undefined;

  const handler = () => {
    const h = props.node.p['on-select'];
    return isHandler(h) ? h : null;
  };
  const clickable = (id: string) => !!handler() && (spec().selectable?.has(id) ?? true);
  const select = (id: string) => {
    const h = handler();
    if (h && clickable(id)) emitHandler(h, { id });
  };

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
        <div class="plot-area dag-area" ref={area} onPointerLeave={() => setHover(null)}>
          <Show when={layout()}>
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
                      const geom = () => {
                        const a = L().pos.get(e().from);
                        const b = L().pos.get(e().to);
                        return a && b ? edgeGeometry(a, b, L().nodeW) : { d: '', mid: ORIGIN };
                      };
                      onCleanup(() => surges.delete(key));
                      return (
                        <g
                          class={`dag-edge ${edgeSign(e())}${focus()?.edges.has(key) ? ' lit' : ''}`}
                          data-edge={key}
                        >
                          <path class="dag-edge-base" d={geom().d} style={{ 'stroke-width': `${edgeWidth(e(), maxW())}px` }} />
                          <Show when={e().weight !== null}>
                            <path
                              class="dag-edge-flow"
                              d={geom().d}
                              style={{ 'animation-duration': `${flowSeconds(e(), maxW())}s` }}
                            />
                          </Show>
                          <path
                            class="dag-edge-surge"
                            d={geom().d}
                            pathLength="1"
                            ref={(el) => surges.set(key, el)}
                            style={{ 'stroke-width': `${edgeWidth(e(), maxW()) + 2}px` }}
                          />
                          <Show when={e().label || e().weight !== null}>
                            <text class="dag-edge-label" x={geom().mid.x} y={geom().mid.y - 6}>
                              {[e().label, e().weight !== null ? formatNumber(e().weight!, e().format) : '']
                                .filter(Boolean)
                                .join(' ')}
                            </text>
                          </Show>
                        </g>
                      );
                    }}
                  </For>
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
                          spec().selected === id ? 'selected' : '',
                          clickable(id) ? 'clickable' : '',
                          focus()?.nodes.has(id) ? 'lit' : '',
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
                          aria-label={`${n().label}${valueText(id) ? `: ${valueText(id)}` : ''}`}
                          onPointerEnter={() => setHover(id)}
                          onClick={() => select(id)}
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
          <Show when={hover() && layout() ? hover() : null}>
            {(id) => {
              const n = () => byId().get(id()) ?? GONE_NODE;
              const p = () => layout()?.pos.get(id()) ?? ORIGIN;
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
                    top: `${p().y - (layout()?.nodeH ?? 0) / 2}px`,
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
                        <span class="num">
                          {[r.e.label, r.e.weight !== null ? formatNumber(r.e.weight, r.e.format) : '']
                            .filter(Boolean)
                            .join(' ') || 'causes'}
                        </span>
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
