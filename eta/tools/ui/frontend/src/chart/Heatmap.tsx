import { For, Index, Show, createMemo, createSignal } from 'solid-js';
import type { UiNode } from '../model';
import { emitHandler, isHandler } from '../model';
import { formatNumber } from '../format';
import { InfoButton, hasInfo } from '../info';
import { theme } from '../theme';
import {
  cellColor, cellInk, columnLabelStride, heatmapScale, isDense, legendGradient, legendTicks, parseHeatmap,
  validateHeatmap, valueAt,
} from './heatmapModel';

interface Hover {
  row: number;
  col: number;
  x: number;
  y: number;
}

/**
 * Heatmap as a CSS grid: crisp labels, real hit targets, accessible cells,
 * and colour changes that animate via CSS transitions. Rows are selectable
 * (linked to other charts through Eta state).
 */
export function Heatmap(props: { node: UiNode }) {
  let grid!: HTMLDivElement;
  const spec = createMemo(() => parseHeatmap(props.node.p as Record<string, unknown>));
  const problem = createMemo(() => validateHeatmap(spec()));
  const scale = createMemo(() => heatmapScale(spec(), theme()));
  const [hover, setHover] = createSignal<Hover | null>(null);
  const handler = () => {
    const h = props.node.p['on-select'];
    return isHandler(h) ? h : null;
  };

  const select = (row: number, col: number) => {
    const h = handler();
    if (!h) return;
    const s = spec();
    emitHandler(h, { row, col, index: row, key: s.rows[row], column: s.cols[col] });
  };

  const onEnter = (row: number, col: number, ev: MouseEvent) => {
    const r = grid.getBoundingClientRect();
    const c = (ev.currentTarget as HTMLElement).getBoundingClientRect();
    setHover({ row, col, x: c.left - r.left + c.width / 2, y: c.top - r.top });
  };

  // An explicit 'height fixes the section; rows then share the space left
  // after the header and legend instead of keeping their natural height.
  const height = () => (typeof props.node.p.height === 'number' ? props.node.p.height : null);
  const title = () => (typeof props.node.p.title === 'string' ? props.node.p.title : '');
  const subtitle = () => (typeof props.node.p.subtitle === 'string' ? props.node.p.subtitle : '');
  const dense = () => isDense(spec().cols.length);
  const stride = () => columnLabelStride(spec().cols.length);

  return (
    <section
      class={height() === null ? 'plot heatmap fixed-height' : 'plot heatmap fixed-height sized'}
      style={height() === null ? undefined : { height: `${height()}px` }}
      data-testid="heatmap"
    >
      <Show when={title() || subtitle() || hasInfo(props.node.p)}>
        <header class="plot-head">
          <span class="plot-title">{title()}</span>
          <span class="plot-subtitle">{subtitle()}</span>
          <InfoButton id={props.node.id} title={title()} p={props.node.p as Record<string, unknown>} />
        </header>
      </Show>
      <Show when={!problem()} fallback={<div class="plot-fallback" role="alert">{problem()}</div>}>
        <div
          class={dense() ? 'heatmap-grid dense' : 'heatmap-grid'}
          ref={grid}
          role="grid"
          aria-rowcount={spec().rows.length}
          aria-colcount={spec().cols.length}
          style={{
            'grid-template-columns': `max-content repeat(${spec().cols.length}, minmax(${dense() ? 3 : 44}px, 1fr))`,
            'grid-template-rows': height() === null ? undefined : `auto repeat(${spec().rows.length}, minmax(0, 1fr))`,
          }}
          onMouseLeave={() => setHover(null)}
        >
          <span class="heatmap-corner" />
          <Index each={spec().cols}>
            {(c, i) => (
              <span class="heatmap-col" role="columnheader" aria-label={c()}>
                {i % stride() === 0 ? c() : ''}
              </span>
            )}
          </Index>
          <Index each={spec().rows}>
            {(rowLabel, r) => (
              <>
                <span
                  class={spec().selectedRow === r ? 'heatmap-row selected' : 'heatmap-row'}
                  role="rowheader"
                  onClick={() => select(r, 0)}
                >
                  {rowLabel()}
                </span>
                <Index each={spec().cols}>
                  {(_, c) => {
                    const v = () => valueAt(spec(), r, c);
                    const fill = () => cellColor(scale(), v());
                    return (
                      <button
                        type="button"
                        class={spec().selectedRow === r ? 'heatmap-cell selected' : 'heatmap-cell'}
                        role="gridcell"
                        aria-label={`${rowLabel()} × ${spec().cols[c]}: ${formatNumber(v(), spec().format)}`}
                        data-row={r}
                        data-col={c}
                        style={{ background: fill(), color: cellInk(fill()) }}
                        onMouseEnter={(ev) => onEnter(r, c, ev)}
                        onClick={() => select(r, c)}
                      >
                        <Show when={spec().showValues && !dense()}>{formatNumber(v(), spec().format)}</Show>
                      </button>
                    );
                  }}
                </Index>
              </>
            )}
          </Index>
          <Show when={hover()}>
            {(h) => (
              <div class="tooltip heatmap-tip" role="tooltip"
                style={{ left: `${h().x}px`, top: `${h().y}px`, transform: 'translate(-50%, calc(-100% - 8px))' }}>
                <div class="tooltip-title">{spec().rows[h().row]}</div>
                <div class="tooltip-row">
                  <span>{spec().cols[h().col]}</span>
                  <span class="num">{formatNumber(valueAt(spec(), h().row, h().col), spec().format)}</span>
                </div>
              </div>
            )}
          </Show>
        </div>
        <div class="heatmap-legend" aria-label="Colour scale">
          <Show when={spec().legend}>
            <span class="heatmap-legend-label">{spec().legend}</span>
          </Show>
          <div class="heatmap-legend-scale">
            <div class="heatmap-legend-bar" style={{ background: legendGradient(scale()) }} />
            <div class="heatmap-legend-ticks">
              <For each={legendTicks(scale(), spec().format)}>
                {(t) => <span class="num" style={{ left: `${t.at * 100}%` }}>{t.label}</span>}
              </For>
            </div>
          </div>
        </div>
      </Show>
    </section>
  );
}
