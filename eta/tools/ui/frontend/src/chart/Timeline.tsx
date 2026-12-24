/**
 * Timeline (SVG): one lane per row, spans of time on each, point marks, and
 * arrows from one lane to another at an instant (a message, say). Styled
 * through theme tokens only (--series-*, --critical, --text-*, --grid,
 * --axis), so a theme change restyles it with the rest of the app.
 *
 *   'on-select   click a lane's label → { id, index }
 *
 * With 'window, the view is the last `window` microseconds, so a timeline
 * fed by a live trace scrolls as it grows.
 */

import { For, Show, createMemo, createSignal, onCleanup } from 'solid-js';
import type { UiNode } from '../model';
import { emitHandler, isHandler } from '../model';
import { InfoButton, hasInfo } from '../info';
import { formatDuration, inView, parseTimeline, timeDomain, timeTicks, validateTimeline } from './timelineModel';

const LABEL_W = 150;
const LANE_H = 24;
const AXIS_H = 24;
const PAD_R = 10;
const MARK_R = 4;

interface Hover {
  x: number;
  y: number;
  title: string;
  detail: string;
}

export function Timeline(props: { node: UiNode }) {
  const spec = createMemo(() => parseTimeline(props.node.p as Record<string, unknown>));
  const problem = createMemo(() => validateTimeline(spec()));
  const arrowId = () => `tl-arrow-${props.node.id.replace(/[^A-Za-z0-9_-]/g, '-')}`;
  const [width, setWidth] = createSignal(0);
  const [hover, setHover] = createSignal<Hover | null>(null);
  // The plot area exists only while the timeline is valid: measure it
  // whenever it is created.
  const measure = (area: HTMLDivElement) => {
    setWidth(area.clientWidth);
    if (typeof ResizeObserver === 'undefined') return;
    const ro = new ResizeObserver(([e]) => setWidth(e.contentRect.width));
    ro.observe(area);
    onCleanup(() => ro.disconnect());
  };

  const domain = createMemo(() => timeDomain(spec()));
  const shown = createMemo(() => inView(spec(), domain()[0], domain()[1]));
  const laneIndex = createMemo(() => new Map(spec().lanes.map((l, i) => [l.id, i])));
  const plotW = () => Math.max(40, width() - LABEL_W - PAD_R);
  const x = (t: number) => {
    const [lo, hi] = domain();
    return LABEL_W + ((t - lo) / (hi - lo)) * plotW();
  };
  const laneTop = (id: string) => (laneIndex().get(id) ?? 0) * LANE_H;
  const laneMid = (id: string) => laneTop(id) + LANE_H / 2;
  const svgH = () => spec().lanes.length * LANE_H + AXIS_H;
  const ticks = createMemo(() => timeTicks(domain()[0], domain()[1], Math.max(2, Math.floor(plotW() / 110))));
  const laneLabel = (id: string) => spec().lanes[laneIndex().get(id) ?? 0]?.label ?? id;

  const title = () => (typeof props.node.p.title === 'string' ? props.node.p.title : '');
  const subtitle = () => (typeof props.node.p.subtitle === 'string' ? props.node.p.subtitle : '');
  const height = () => (typeof props.node.p.height === 'number' ? props.node.p.height : null);

  const select = (id: string) => {
    const h = props.node.p['on-select'];
    if (!isHandler(h)) return;
    emitHandler(h, { id, index: laneIndex().get(id) ?? -1 });
  };
  const show = (ev: MouseEvent, title: string, detail: string) => {
    const r = area.getBoundingClientRect();
    setHover({ x: ev.clientX - r.left, y: ev.clientY - r.top, title, detail });
  };

  return (
    <section class="plot timeline" data-testid="timeline">
      <Show when={title() || subtitle() || hasInfo(props.node.p)}>
        <header class="plot-head">
          <span class="plot-title">{title()}</span>
          <span class="plot-subtitle">{subtitle()}</span>
          <InfoButton id={props.node.id} title={title()} p={props.node.p as Record<string, unknown>} />
        </header>
      </Show>
      <Show when={!problem()} fallback={<div class="plot-fallback" role="alert">{problem()}</div>}>
        <div
          class="timeline-area"
          ref={measure}
          style={height() === null ? undefined : { 'max-height': `${height()}px` }}
          onMouseLeave={() => setHover(null)}
        >
          <svg
            class="timeline-svg"
            width={Math.max(width(), LABEL_W + 40)}
            height={svgH()}
            role="img"
            aria-label={`${title() || 'Timeline'}: ${spec().lanes.length} lanes, ${formatDuration(domain()[1] - domain()[0])} shown`}
          >
            <defs>
              <marker id={arrowId()} viewBox="0 0 8 8" refX="7" refY="4" markerWidth="6" markerHeight="6" orient="auto-start-reverse">
                <path d="M0,0 L8,4 L0,8 z" class="tl-arrowhead" />
              </marker>
            </defs>
            <For each={spec().lanes}>
              {(lane, i) => (
                <g class={spec().selected === lane.id ? 'tl-lane selected' : 'tl-lane'}>
                  <rect class={i() % 2 ? 'tl-lane-bg odd' : 'tl-lane-bg'} x={0} y={i() * LANE_H} width={LABEL_W + plotW()} height={LANE_H} />
                  <text
                    class="tl-lane-label"
                    x={8}
                    y={i() * LANE_H + LANE_H / 2}
                    role="button"
                    tabindex={0}
                    aria-label={lane.label}
                    onClick={() => select(lane.id)}
                    onKeyDown={(e) => { if (e.key === 'Enter' || e.key === ' ') select(lane.id); }}
                    onMouseEnter={(e) => lane.note && show(e, lane.label, lane.note)}
                  >
                    {lane.label.length > 22 ? `${lane.label.slice(0, 21)}…` : lane.label}
                  </text>
                </g>
              )}
            </For>
            <For each={ticks()}>
              {(t) => (
                <g class="tl-tick">
                  <line class="tl-grid" x1={x(t.at)} x2={x(t.at)} y1={0} y2={spec().lanes.length * LANE_H} />
                  <text class="tl-tick-label" x={x(t.at)} y={spec().lanes.length * LANE_H + 16}>{t.label}</text>
                </g>
              )}
            </For>
            <For each={shown().spans}>
              {(sp) => {
                const x0 = () => Math.max(LABEL_W, x(sp.start));
                const x1 = () => Math.min(LABEL_W + plotW(), x(sp.end));
                return (
                  <rect
                    class={`tl-span${sp.tone ? ` tone-${sp.tone}` : ''}`}
                    x={x0()}
                    y={laneTop(sp.lane) + 5}
                    width={Math.max(1, x1() - x0())}
                    height={LANE_H - 10}
                    rx={2}
                    onMouseEnter={(e) => show(e, laneLabel(sp.lane), `${sp.label ? `${sp.label} · ` : ''}${formatDuration(sp.end - sp.start)}`)}
                  />
                );
              }}
            </For>
            <For each={shown().arrows}>
              {(a) => (
                <line
                  class="tl-arrow"
                  x1={x(a.at)}
                  x2={x(a.at)}
                  y1={laneMid(a.from)}
                  y2={laneMid(a.to) + (laneMid(a.to) > laneMid(a.from) ? -MARK_R : MARK_R)}
                  marker-end={a.from === a.to ? undefined : `url(#${arrowId()})`}
                  onMouseEnter={(e) => show(e, `${laneLabel(a.from)} → ${laneLabel(a.to)}`, a.label)}
                />
              )}
            </For>
            <For each={shown().marks}>
              {(m) => {
                const cx = () => x(m.at);
                const cy = () => laneMid(m.lane);
                const enter = (e: MouseEvent) => show(e, laneLabel(m.lane), m.label || m.kind);
                return (
                  <Show
                    when={m.kind === 'error'}
                    fallback={
                      <Show
                        when={m.kind === 'end'}
                        fallback={<circle class={`tl-mark kind-${m.kind}`} cx={cx()} cy={cy()} r={MARK_R} onMouseEnter={enter} />}
                      >
                        <rect class="tl-mark kind-end" x={cx() - 1.5} y={cy() - LANE_H / 2 + 4} width={3} height={LANE_H - 8} onMouseEnter={enter} />
                      </Show>
                    }
                  >
                    <path
                      class="tl-mark kind-error"
                      d={`M${cx()},${cy() - MARK_R - 1} L${cx() + MARK_R + 1},${cy()} L${cx()},${cy() + MARK_R + 1} L${cx() - MARK_R - 1},${cy()} z`}
                      onMouseEnter={enter}
                    />
                  </Show>
                );
              }}
            </For>
          </svg>
          <Show when={hover()}>
            {(h) => (
              <div class="tooltip timeline-tip" role="tooltip"
                style={{ left: `${h().x}px`, top: `${h().y}px`, transform: 'translate(-50%, calc(-100% - 10px))' }}>
                <div class="tooltip-title">{h().title}</div>
                <Show when={h().detail}><div class="tooltip-row"><span>{h().detail}</span></div></Show>
              </div>
            )}
          </Show>
        </div>
      </Show>
    </section>
  );
}
