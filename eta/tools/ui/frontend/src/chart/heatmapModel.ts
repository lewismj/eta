/**
 * Heatmap model (pure): shape validation, colour scale choice, legend and
 * cell lookup. Rendering is in Heatmap.tsx.
 */

import { formatNumber } from '../format';
import { ColorScale, Theme, divergingScale, rgbToHex, sequentialScale, symmetricExtent } from './color';
import type { NumArray } from './marks';
import { toNumbers } from './marks';

export interface HeatmapSpec {
  rows: string[];
  cols: string[];
  /** Row-major values, rows.length * cols.length. */
  values: NumArray;
  scale: 'diverging' | 'sequential';
  /** Optional explicit domain: [min, max] (diverging uses [-m, m] if absent). */
  min?: number;
  max?: number;
  /**
   * Diverging only: the neutral value (default 0). When given, each arm is
   * scaled to its own side: [min, mid] and [mid, max], from the data where
   * min or max is absent (e.g. portfolio weights around equal weight).
   */
  mid?: number;
  format: string;
  selectedRow: number | null;
  showValues: boolean;
  /** Caption for the colour scale (what the colours measure), or ''. */
  legend: string;
}

const labels = (v: unknown): string[] =>
  Array.isArray(v) ? v.map((x) => (typeof x === 'string' ? x : String(x))) : v instanceof Float64Array ? Array.from(v, String) : [];

export function parseHeatmap(p: Record<string, unknown>): HeatmapSpec {
  const rows = labels(p.rows);
  const cols = labels(p.cols);
  const sel = p['selected-row'];
  return {
    rows,
    cols,
    values: toNumbers(p.values),
    scale: p.scale === 'sequential' ? 'sequential' : 'diverging',
    min: typeof p.min === 'number' ? p.min : undefined,
    max: typeof p.max === 'number' ? p.max : undefined,
    mid: typeof p.mid === 'number' ? p.mid : undefined,
    format: typeof p.format === 'string' ? p.format : 'num',
    selectedRow: typeof sel === 'number' ? sel : typeof sel === 'string' ? Math.max(-1, rows.indexOf(sel)) : null,
    showValues: p['show-values'] === true,
    legend: typeof p.legend === 'string' ? p.legend : '',
  };
}

/** Above this many columns the grid is dense: cells may be a few pixels wide. */
export const DENSE_COLUMNS = 24;

/** Whether the grid is dense (thin cells, sparse column labels, no values). */
export const isDense = (cols: number): boolean => cols > DENSE_COLUMNS;

/**
 * Label every stride-th column: all of them in a normal grid, about twelve
 * across a dense one, so labels never overlap.
 */
export function columnLabelStride(cols: number): number {
  return isDense(cols) ? Math.ceil(cols / 12) : 1;
}

/** Problems that make the heatmap unrenderable (shown instead of the grid). */
export function validateHeatmap(h: HeatmapSpec): string | null {
  if (h.rows.length === 0 || h.cols.length === 0) return 'heatmap needs row and column labels';
  if (h.values.length !== h.rows.length * h.cols.length) {
    return `heatmap expects ${h.rows.length} × ${h.cols.length} = ${h.rows.length * h.cols.length} values, got ${h.values.length}`;
  }
  return null;
}

function dataExtent(values: NumArray): [number, number] {
  let lo = Infinity, hi = -Infinity;
  for (let i = 0; i < values.length; i++) {
    const v = values[i];
    if (!Number.isFinite(v)) continue;
    lo = Math.min(lo, v);
    hi = Math.max(hi, v);
  }
  return Number.isFinite(lo) ? [lo, hi] : [0, 1];
}

export function heatmapScale(h: HeatmapSpec, theme: Theme): ColorScale {
  if (h.scale === 'sequential') {
    const [lo, hi] = dataExtent(h.values);
    return sequentialScale(h.min ?? lo, h.max ?? hi, theme);
  }
  if (h.mid !== undefined) {
    const [lo, hi] = dataExtent(h.values);
    return divergingScale(Math.min(h.min ?? lo, h.mid), h.mid, Math.max(h.max ?? hi, h.mid), theme);
  }
  const m = h.max !== undefined || h.min !== undefined
    ? Math.max(Math.abs(h.min ?? 0), Math.abs(h.max ?? 0))
    : symmetricExtent(h.values);
  return divergingScale(-m, 0, m, theme);
}

export const valueAt = (h: HeatmapSpec, row: number, col: number): number => h.values[row * h.cols.length + col];

export function cellColor(scale: ColorScale, v: number): string {
  return rgbToHex(scale.color(v));
}

/** Ink for a value printed on a cell: light text on dark fills and vice versa. */
export function cellInk(hex: string): string {
  const n = parseInt(hex.slice(1), 16);
  const r = (n >> 16) & 255, g = (n >> 8) & 255, b = n & 255;
  const lum = (0.2126 * r + 0.7152 * g + 0.0722 * b) / 255;
  return lum > 0.55 ? '#0b0b0b' : '#ffffff';
}

export interface LegendTick {
  /** Position 0..1 along the legend bar. */
  at: number;
  label: string;
}

/**
 * Five labelled values along the legend: the ends, the middle, and the
 * quarter points. Diverging: the midpoint sits at the centre and each arm
 * is labelled at its own halfway value (the arms may differ in length).
 */
export function legendTicks(scale: ColorScale, format: string): LegendTick[] {
  const d = scale.domain;
  const fmt = (v: number) => formatNumber(v, format);
  if (scale.kind === 'diverging') {
    const [lo, mid, hi] = d;
    return [
      { at: 0, label: fmt(lo) },
      { at: 0.25, label: fmt((lo + mid) / 2) },
      { at: 0.5, label: fmt(mid) },
      { at: 0.75, label: fmt((mid + hi) / 2) },
      { at: 1, label: fmt(hi) },
    ];
  }
  const [lo, hi] = d;
  return [0, 0.25, 0.5, 0.75, 1].map((at) => ({ at, label: fmt(lo + at * (hi - lo)) }));
}

/** CSS linear-gradient for the legend bar. */
export function legendGradient(scale: ColorScale, stops = 9): string {
  const colors = scale.legend(stops);
  return `linear-gradient(90deg, ${colors.map((c, i) => `${c} ${Math.round((i / (stops - 1)) * 100)}%`).join(', ')})`;
}
