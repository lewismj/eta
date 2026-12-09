/**
 * Fixture scenes for visual tests: UI trees in the std.ui wire format
 * ({t, id, p, c}), built from deterministic data.
 */

export interface Node {
  t: string;
  id: string;
  p: Record<string, unknown>;
  c: Node[];
}

let seq = 0;
const node = (t: string, p: Record<string, unknown> = {}, c: Node[] = []): Node => ({ t, id: `r/${seq++}`, p, c });
const axis = (label: string, format: string) => node('axis', { label, format });

/** Park-Miller generator for repeatable data. */
function rng(seed: number) {
  let x = seed;
  return () => {
    x = (x * 16807) % 2147483647;
    return x / 2147483647;
  };
}

export function scatterScene(): Node {
  const r = rng(7);
  const xs: number[] = [], ys: number[] = [], keys: number[] = [];
  for (let i = 0; i < 300; i++) {
    const a = r(), b = r();
    xs.push(0.05 + 0.15 * a + 0.02 * b);
    ys.push(0.03 + 0.04 * Math.sqrt(a) + 0.01 * (b - 0.5));
    keys.push(i);
  }
  return node('window', { title: 'Scatter' }, [
    node('plot', { title: 'Risk and return', subtitle: '300 portfolios', x: axis('Risk', 'pct'), y: axis('Return', 'pct') }, [
      node('points', { xs, ys, keys, selected: 42 }),
    ]),
  ]);
}

export function profileScene(): Node {
  const ts = Array.from({ length: 60 }, (_, k) => ((k + 1) * 5) / 60);
  const epe = ts.map((t) => 40000 * Math.sqrt(t));
  const wwr = ts.map((t) => 52000 * Math.sqrt(t) * (1 - 0.05 * t));
  const ene = ts.map((t) => -30000 * Math.sqrt(t));
  const lo = ts.map((t) => -90000 * Math.sqrt(t));
  const hi = ts.map((t) => 110000 * Math.sqrt(t));
  return node('window', { title: 'Profile' }, [
    node('plot', { title: 'Exposure profile', x: axis('Years', 'num'), y: axis('Exposure', 'usd') }, [
      node('area', { xs: ts, y0s: lo, y1s: hi, fill: 'band', opacity: 0.18, series: 'Expected exposure' }),
      node('area', { xs: ts, y0s: false, y1s: epe, opacity: 0.22, series: 'Expected exposure' }),
      node('line', { xs: ts, ys: epe, label: 'Expected exposure' }),
      node('line', { xs: ts, ys: wwr, label: 'Conditional on default', emphasis: true }),
      node('line', { xs: ts, ys: ene, label: 'Expected negative exposure' }),
    ]),
  ]);
}

const names = Array.from({ length: 12 }, (_, i) => `CP-${String(i + 1).padStart(2, '0')}`);

export function barsAndHeatmapScene(): Node {
  const values = names.map((_, i) => 9000 - i * 600 + (i % 3) * 150);
  const elastic: number[] = [];
  for (let i = 0; i < names.length; i++) elastic.push(0.3 + (i % 5) * 0.4, -0.5 + (i % 4) * 0.35, 0.1 * ((i % 7) - 3));
  return node('window', { title: 'Bars and heatmap' }, [
    node('row', {}, [
      node('plot', { title: 'CVA by counterparty', x: axis('CVA', 'usd') }, [
        node('bars', { categories: names, values, label: 'CVA', selected: 'CP-03' }),
      ]),
      node('heatmap', {
        title: 'CVA elasticity', rows: names, cols: ['Oil', 'USD 10y', 'EUR/USD'], values: elastic,
        format: 'num', 'selected-row': 'CP-03',
      }),
    ]),
  ]);
}

export function controlsScene(): Node {
  const cps = names.slice(0, 8);
  return node('window', { title: 'Controls' }, [
    node('row', {}, [
      node('panel', { title: 'Assumptions', width: 300 }, [
        node('slider', { label: 'Wrong-way correlation (rho)', min: -0.6, max: 0.9, step: 0.05, value: 0.35, format: 'num' }),
        node('select', { label: 'Macro shock', options: [['none', 'No macro shock'], ['oil', 'Oil']], value: 'oil' }),
        node('toggle', { label: 'Collateralised (CSA)', value: true }),
        node('divider'),
        node('stat', { label: 'Book CVA with wrong-way risk', value: 118302.4, format: 'usd' }),
        node('kv', { rows: [['Independent CVA', 98000], ['Wrong-way add-on', 20302.4]], format: 'usd' }),
        node('button', { label: 'Apply stress scenario', variant: 'primary' }),
      ]),
      node('table', {
        title: 'Counterparties', height: 360, selected: 'CP-02',
        columns: [
          { key: 'name', label: 'Counterparty' },
          { key: 'sector', label: 'Sector' },
          { key: 'cva', label: 'CVA', format: 'usd' },
          { key: 'addon', label: 'Add-on', format: 'pct' },
        ],
        data: {
          name: cps,
          sector: cps.map((_, i) => ['Energy', 'Banks', 'Utilities', 'Industrials'][i % 4]),
          cva: cps.map((_, i) => 9000 - i * 700),
          addon: cps.map((_, i) => 0.05 + i * 0.03),
        },
        keys: cps,
      }),
    ]),
  ]);
}

export function surfaceScene(): Node {
  const qs = [0.5, 0.6, 0.7, 0.8, 0.85, 0.9, 0.925, 0.95, 0.975, 0.99];
  const ts = Array.from({ length: 30 }, (_, k) => ((2 * k + 2) * 5) / 60);
  const z: number[] = [];
  for (const q of qs) for (const t of ts) z.push(Math.max(0, 80000 * Math.sqrt(t) * (q - 0.45) * 2.2));
  return node('window', { title: 'Surface' }, [
    node('surface', {
      title: 'Exposure surface', xs: ts, ys: qs, zs: z,
      x: axis('Years', 'num'), y: axis('Quantile', 'pct'), z: axis('Exposure', 'usd'),
    }),
  ]);
}

/**
 * A histogram of `bins` bins with a marker line. Ids are fixed, so sending
 * it again with another bin count updates the same layers in place.
 */
export function histogramScene(bins: number): Node {
  const xs = Array.from({ length: bins }, (_, i) => i / 10);
  const ys = xs.map((_, i) => 1 + ((i * 7) % 5));
  const fixed = (id: string, t: string, p: Record<string, unknown>, c: Node[] = []): Node => ({ t, id, p, c });
  return fixed('h', 'window', { title: 'Histogram' }, [
    fixed('h/0', 'plot', {
      title: 'Growing histogram',
      x: fixed('h/x', 'axis', { label: 'Value', format: 'num' }),
      y: fixed('h/y', 'axis', { label: 'Count', format: 'int' }),
    }, [
      fixed('h/0/0', 'area', { xs, y1s: ys, y0s: false, label: 'Counts', key: 'hist' }),
      fixed('h/0/1', 'line', { xs: [0.5, 0.5], ys: [0, 5], label: 'Marker', key: 'marker' }),
    ]),
  ]);
}

export function render(tree: Node) {
  return [{ type: 'render', rev: 1, tree }];
}
