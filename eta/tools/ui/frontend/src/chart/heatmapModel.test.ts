import { describe, expect, it } from 'vitest';
import {
  cellColor, cellInk, columnLabelStride, heatmapScale, isDense, legendGradient, legendTicks, parseHeatmap,
  validateHeatmap, valueAt,
} from './heatmapModel';

const p = {
  rows: ['CP-01', 'CP-02'],
  cols: ['oil', 'usd-10y', 'eur-usd'],
  values: [0.5, -0.2, 0, 2.9, 0.1, -1.5],
  format: 'num',
};

describe('parseHeatmap', () => {
  it('reads labels, values and defaults', () => {
    const h = parseHeatmap(p);
    expect(h.rows).toEqual(['CP-01', 'CP-02']);
    expect(h.scale).toBe('diverging');
    expect(h.selectedRow).toBeNull();
    expect(h.showValues).toBe(false);
    expect(valueAt(h, 1, 0)).toBe(2.9);
    expect(valueAt(h, 0, 2)).toBe(0);
  });
  it('selected row accepts an index or a label', () => {
    expect(parseHeatmap({ ...p, 'selected-row': 1 }).selectedRow).toBe(1);
    expect(parseHeatmap({ ...p, 'selected-row': 'CP-02' }).selectedRow).toBe(1);
    expect(parseHeatmap({ ...p, 'selected-row': 'missing' }).selectedRow).toBe(-1);
  });
  it('accepts Float64Array values and numeric labels', () => {
    const h = parseHeatmap({ ...p, values: new Float64Array(p.values), cols: [1, 2, 3] });
    expect(h.cols).toEqual(['1', '2', '3']);
    expect(h.values.length).toBe(6);
  });
});

describe('validateHeatmap', () => {
  it('accepts a consistent shape', () => {
    expect(validateHeatmap(parseHeatmap(p))).toBeNull();
  });
  it('reports a size mismatch with the expected count', () => {
    expect(validateHeatmap(parseHeatmap({ ...p, values: [1, 2] }))).toMatch(/2 × 3 = 6 values, got 2/);
  });
  it('requires labels', () => {
    expect(validateHeatmap(parseHeatmap({ ...p, rows: [] }))).toMatch(/labels/);
  });
});

describe('heatmapScale', () => {
  it('diverging is symmetric around zero over the data', () => {
    const s = heatmapScale(parseHeatmap(p), 'classic-dark');
    expect(s.kind).toBe('diverging');
    expect(s.domain).toEqual([-2.9, 0, 2.9]);
  });
  it('explicit bounds override the data extent', () => {
    const s = heatmapScale(parseHeatmap({ ...p, max: 5 }), 'classic-dark');
    expect(s.domain).toEqual([-5, 0, 5]);
  });
  it('sequential spans the data', () => {
    const s = heatmapScale(parseHeatmap({ ...p, scale: 'sequential' }), 'classic-dark');
    expect(s.domain).toEqual([-1.5, 2.9]);
  });
  it('an explicit mid centres the diverging scale, each arm on its own side', () => {
    const w = { ...p, values: [0.0, 0.02, 0.028, 0.03, 0.1, 0.15], mid: 0.028, min: 0 };
    const s = heatmapScale(parseHeatmap(w), 'classic-dark');
    expect(s.domain).toEqual([0, 0.028, 0.15]);
    expect(cellColor(s, 0.028)).toBe('#3a4048');
    expect(cellColor(s, 0)).toBe(cellColor(s, -1)); // full negative pole
    expect(cellColor(s, 0.15)).toBe(cellColor(s, 1)); // full positive pole
  });
  it('the legend keeps the midpoint at its centre for an uneven domain', () => {
    const s = heatmapScale(parseHeatmap({ ...p, values: [0, 0.15], mid: 0.03 }), 'classic-dark');
    expect(s.legend(5)[2]).toBe('#3a4048');
  });
  it('zero maps to the neutral midpoint', () => {
    const s = heatmapScale(parseHeatmap(p), 'classic-dark');
    expect(cellColor(s, 0)).toBe('#3a4048');
  });
});

describe('legend and ink', () => {
  it('diverging legend labels the ends, the midpoint and each arm halfway', () => {
    const s = heatmapScale(parseHeatmap({ ...p, scale: 'diverging', mid: 1, min: -1, max: 5 }), 'classic-dark');
    const t = legendTicks(s, 'num');
    expect(t.map((x) => x.at)).toEqual([0, 0.25, 0.5, 0.75, 1]);
    expect(t.map((x) => x.label)).toEqual(['−1.00', '0', '1.00', '3.00', '5.00']);
  });
  it('sequential legend labels five evenly spaced values', () => {
    const s = heatmapScale(parseHeatmap({ ...p, scale: 'sequential', min: 0, max: 0.2 }), 'classic-dark');
    const t = legendTicks(s, 'pct');
    expect(t.map((x) => x.at)).toEqual([0, 0.25, 0.5, 0.75, 1]);
    expect(t.map((x) => x.label)).toEqual(['0%', '5.00%', '10.00%', '15.00%', '20.00%']);
  });
  it('a legend caption is read from the props', () => {
    expect(parseHeatmap({ ...p, legend: 'Share' }).legend).toBe('Share');
    expect(parseHeatmap(p).legend).toBe('');
  });
  it('many columns make the grid dense, labelling about twelve of them', () => {
    expect(isDense(24)).toBe(false);
    expect(columnLabelStride(24)).toBe(1);
    expect(isDense(240)).toBe(true);
    expect(columnLabelStride(240)).toBe(20);
    expect(columnLabelStride(151)).toBe(13);
  });
  it('gradient lists every stop with a position', () => {
    const g = legendGradient(heatmapScale(parseHeatmap(p), 'classic-dark'), 5);
    expect(g.startsWith('linear-gradient(90deg,')).toBe(true);
    expect(g).toContain('0%');
    expect(g).toContain('100%');
  });
  it('ink contrasts with the fill', () => {
    expect(cellInk('#ffffff')).toBe('#0b0b0b');
    expect(cellInk('#1a1a19')).toBe('#ffffff');
  });
});
