import { describe, expect, it } from 'vitest';
import {
  DAG_GAP_MIN, arrowHead, boxExit, cascade, labelLines, edgeGeometry, edgeSign, edgeWidth, flowSeconds, focusSet,
  freeEdgeGeometry, layoutDag, layoutEdge, maxAbsWeight, numericValues, orderColumns, parseDag, pinned, rankNodes, topoOrder,
  tweenPositions, validateDag,
} from './dagModel';

// The WWR mechanism: drivers -> hazard -> default -> cva, factor -> {default, exposure}.
const wwr = {
  nodes: [
    { id: 'oil', label: 'Oil', value: 0.1, format: 'pct', group: 'driver' },
    { id: 'usd', label: 'USD 10y', value: 0, format: 'pct', group: 'driver' },
    { id: 'hazard', label: 'Hazard', value: 0.02, format: 'pct' },
    { id: 'factor', label: 'Systemic factor', group: 'latent' },
    { id: 'default', label: 'Default', value: 0.1, format: 'pct' },
    { id: 'exposure', label: 'EE | default', value: 150000, format: 'usd' },
    { id: 'cva', label: 'CVA', value: 4000, format: 'usd', group: 'outcome' },
  ],
  edges: [
    { from: 'oil', to: 'hazard', weight: 2.91, label: 'β' },
    { from: 'usd', to: 'hazard', weight: -0.48, label: 'β' },
    { from: 'hazard', to: 'default' },
    { from: 'factor', to: 'default' },
    { from: 'factor', to: 'exposure', weight: 0.35, label: 'ρ' },
    { from: 'default', to: 'cva' },
    { from: 'exposure', to: 'cva' },
  ],
  selected: 'oil',
  selectable: ['oil', 'usd'],
};

describe('parseDag', () => {
  it('reads nodes, edges and defaults', () => {
    const d = parseDag(wwr);
    expect(d.nodes).toHaveLength(7);
    expect(d.nodes[3]).toEqual({
      id: 'factor', label: 'Systemic factor', value: null, format: 'num', group: 'latent', note: '',
      x: null, y: null, mark: '', badge: '',
    });
    expect(d.edges[0]).toMatchObject({ key: 'oil->hazard', weight: 2.91, label: 'β', format: 'num' });
    expect(d.edges[2].weight).toBeNull();
    expect(d.selected).toBe('oil');
    expect([...d.selectable!]).toEqual(['oil', 'usd']);
  });
  it('accepts bare string nodes and string values', () => {
    const d = parseDag({ nodes: ['a', { id: 'b', value: 'MPoR 10d' }], edges: [{ from: 'a', to: 'b' }] });
    expect(d.nodes[0]).toMatchObject({ id: 'a', label: 'a', value: null });
    expect(d.nodes[1].value).toBe('MPoR 10d');
    expect(d.selectable).toBeNull();
  });
});

describe('validateDag', () => {
  const base = (extra: Record<string, unknown>) => parseDag({ nodes: ['a', 'b', 'c'], edges: [], ...extra });
  it('accepts a valid graph', () => expect(validateDag(parseDag(wwr))).toBeNull());
  it('rejects empty, duplicate, unknown, self-loop, duplicate-edge and cyclic graphs', () => {
    expect(validateDag(parseDag({ nodes: [], edges: [] }))).toMatch(/no nodes/);
    expect(validateDag(parseDag({ nodes: ['a', 'a'], edges: [] }))).toMatch(/duplicate node/);
    expect(validateDag(base({ edges: [{ from: 'a', to: 'z' }] }))).toMatch(/unknown node/);
    expect(validateDag(base({ edges: [{ from: 'a', to: 'a' }] }))).toMatch(/self-loop/);
    expect(validateDag(base({ edges: [{ from: 'a', to: 'b' }, { from: 'a', to: 'b' }] }))).toMatch(/duplicate edge/);
    expect(
      validateDag(base({ edges: [{ from: 'a', to: 'b' }, { from: 'b', to: 'c' }, { from: 'c', to: 'a' }] })),
    ).toMatch(/cycle/);
  });
});

describe('ranks and ordering', () => {
  const d = parseDag(wwr);
  it('topological order respects every edge', () => {
    const order = topoOrder(d)!;
    for (const e of d.edges) expect(order.indexOf(e.from)).toBeLessThan(order.indexOf(e.to));
  });
  it('ranks as late as possible: sinks last, sources next to what they feed', () => {
    const r = rankNodes(d);
    expect(r.get('oil')).toBe(0);
    expect(r.get('usd')).toBe(0);
    expect(r.get('hazard')).toBe(1);
    expect(r.get('factor')).toBe(1); // feeds rank-2 nodes, so it sits in column 1
    expect(r.get('default')).toBe(2);
    expect(r.get('exposure')).toBe(2);
    expect(r.get('cva')).toBe(3);
    for (const e of d.edges) expect(r.get(e.from)!).toBeLessThan(r.get(e.to)!);
  });
  it('columns hold every node once', () => {
    const cols = orderColumns(d, rankNodes(d));
    expect(cols.map((c) => c.length)).toEqual([2, 2, 2, 1]);
    expect(cols.flat().sort()).toEqual(d.nodes.map((n) => n.id).sort());
  });
  it('barycenter ordering untangles a crossed pair', () => {
    const x = parseDag({
      nodes: ['a', 'b', 'p', 'q'],
      edges: [{ from: 'a', to: 'q' }, { from: 'b', to: 'p' }],
    });
    const cols = orderColumns(x, rankNodes(x));
    // a->q and b->p cross unless one column flips.
    expect(cols[0].indexOf('a') < cols[0].indexOf('b')).toBe(cols[1].indexOf('q') < cols[1].indexOf('p'));
  });
});

describe('layoutDag', () => {
  const d = parseDag(wwr);
  const L = layoutDag(d, rankNodes(d), 800, 300);
  it('places nodes inside the box, columns left to right', () => {
    for (const p of L.pos.values()) {
      expect(p.x - L.nodeW / 2).toBeGreaterThanOrEqual(0);
      expect(p.x + L.nodeW / 2).toBeLessThanOrEqual(800);
      expect(p.y - L.nodeH / 2).toBeGreaterThanOrEqual(0);
      expect(p.y + L.nodeH / 2).toBeLessThanOrEqual(300);
    }
    expect(L.pos.get('oil')!.x).toBeLessThan(L.pos.get('hazard')!.x);
    expect(L.pos.get('hazard')!.x).toBeLessThan(L.pos.get('cva')!.x);
    expect(L.columns).toBe(4);
  });
  it('a lone node in a column is vertically centred', () => expect(L.pos.get('cva')!.y).toBe(150));
  it('node width shrinks in narrow boxes but stays readable', () => {
    expect(layoutDag(d, rankNodes(d), 300, 300).nodeW).toBe(72);
    expect(layoutDag(d, rankNodes(d), 2000, 300).nodeW).toBe(150);
  });
  it('keeps a gap for edge labels between columns before nodes reach their minimum', () => {
    for (const w of [480, 520, 640]) {
      const l = layoutDag(d, rankNodes(d), w, 300);
      const xs = [...new Set([...l.pos.values()].map((p) => p.x))].sort((a, b) => a - b);
      for (let i = 1; i < xs.length; i++) expect(xs[i] - xs[i - 1] - l.nodeW).toBeGreaterThanOrEqual(DAG_GAP_MIN - 1);
    }
  });
  it('wraps a label too wide for its node and makes the nodes taller', () => {
    const narrow = layoutDag(d, rankNodes(d), 440, 300);
    expect(narrow.lines.get('factor')).toEqual(['SYSTEMIC', 'FACTOR']);
    expect(narrow.lines.get('cva')).toEqual(['CVA']);
    expect(narrow.nodeH).toBe(58);
    expect(layoutDag(d, rankNodes(d), 2000, 300).nodeH).toBe(46);
  });
});

describe('edges', () => {
  const d = parseDag(wwr);
  it('geometry runs side to side with the midpoint between ends', () => {
    const g = edgeGeometry({ x: 100, y: 50 }, { x: 300, y: 150 }, 100);
    expect(g.d.startsWith('M150,50 C')).toBe(true);
    expect(g.d.endsWith('250,150')).toBe(true);
    expect(g.mid).toEqual({ x: 200, y: 100 });
  });
  it('width and flow speed scale with |weight|; sign picks the colour', () => {
    const m = maxAbsWeight(d.edges);
    expect(m).toBe(2.91);
    expect(edgeWidth(d.edges[0], m)).toBe(5);
    expect(edgeWidth(d.edges[2], m)).toBe(1.25);
    expect(flowSeconds(d.edges[0], m)).toBeLessThan(flowSeconds(d.edges[4], m));
    expect([edgeSign(d.edges[0]), edgeSign(d.edges[1]), edgeSign(d.edges[2])]).toEqual(['pos', 'neg', 'neutral']);
  });
});

describe('cascade', () => {
  const d = parseDag(wwr);
  const r = rankNodes(d);
  const before = numericValues(d);
  it('nothing lights when nothing moves', () => {
    const c = cascade(before, new Map(before), d, r, 100);
    expect(c.nodes.size).toBe(0);
  });
  it('a moved driver lights its downstream path, timed by column', () => {
    const after = new Map(before).set('oil', 0.2).set('hazard', 0.03).set('cva', 5000);
    const c = cascade(before, after, d, r, 100);
    expect([...c.nodes.keys()].sort()).toEqual(['cva', 'default', 'hazard', 'oil']);
    expect(c.nodes.get('oil')).toBe(0);
    expect(c.nodes.get('hazard')).toBe(100);
    expect(c.nodes.get('cva')).toBe(300);
    // Each surge arrives exactly when its target lights.
    for (const [key, [delay, dur]] of c.edges) expect(delay + dur).toBe(c.nodes.get(key.split('->')[1]));
    expect(c.edges.has('factor->exposure')).toBe(false);
    expect(c.deltas.get('oil')).toBeCloseTo(1.0);
    expect(c.deltas.get('cva')).toBeCloseTo(0.25);
    expect(c.deltas.has('default')).toBe(false); // lit downstream but its value did not move
  });
  it('a node appearing counts as a change, without a delta', () => {
    const c = cascade(new Map(), new Map([['oil', 0.1]]), d, r, 100);
    expect(c.nodes.has('oil')).toBe(true);
    expect(c.deltas.size).toBe(0);
  });
});

describe('focusSet', () => {
  it('keeps every directed path through the hovered node', () => {
    const f = focusSet(parseDag(wwr), 'hazard');
    expect([...f.nodes].sort()).toEqual(['cva', 'default', 'hazard', 'oil', 'usd']);
    expect([...f.edges].sort()).toEqual(['default->cva', 'hazard->default', 'oil->hazard', 'usd->hazard']);
  });
});

describe('labelLines', () => {
  it('keeps a label that fits, splits at the space nearest the middle, never splits one word', () => {
    expect(labelLines('CVA', 60)).toEqual(['CVA']);
    expect(labelLines('DEFAULT BY 5Y', 70)).toEqual(['DEFAULT', 'BY 5Y']);
    expect(labelLines('EE | DEFAULT', 60)).toEqual(['EE |', 'DEFAULT']);
    expect(labelLines('SUPERCALIFRAGILISTIC', 40)).toEqual(['SUPERCALIFRAGILISTIC']);
  });
});

describe('editing extensions', () => {
  const mixed = {
    nodes: [
      { id: 'a', x: 0, y: 0.5, mark: 'conditioned', badge: 'Z' },
      { id: 'b', x: 0.5, y: 0 },
      { id: 'c', x: 1, y: 0.5 },
    ],
    edges: [
      { from: 'a', to: 'b' },
      { from: 'b', to: 'c', kind: 'undirected', tone: 'open' },
      { from: 'a', to: 'c', kind: 'bidirected' },
    ],
    'selected-edge': 'a->b',
  };

  it('reads positions, marks, badges, edge kinds, tones and the selected edge', () => {
    const d = parseDag(mixed);
    expect(d.nodes[0]).toMatchObject({ x: 0, y: 0.5, mark: 'conditioned', badge: 'Z' });
    expect(d.edges.map((e) => e.key)).toEqual(['a->b', 'b--c', 'a<->c']);
    expect(d.edges[1]).toMatchObject({ kind: 'undirected', tone: 'open' });
    expect(d.selectedEdge).toBe('a->b');
    expect(pinned(d.nodes)).toBe(true);
    expect(d.arrows).toBe(true);
    expect(parseDag(wwr).arrows).toBe(false);
    expect(parseDag({ ...wwr, arrows: true }).arrows).toBe(true);
  });

  it('only directed edges count for cycles, ranks and paths', () => {
    // a -- b plus b -> a is not a cycle; nor is a <-> b with a -> b.
    const d = parseDag({ nodes: ['a', 'b'], edges: [{ from: 'a', to: 'b', kind: 'undirected' }, { from: 'b', to: 'a' }] });
    expect(validateDag(d)).toBeNull();
    expect(topoOrder(d)).toEqual(['b', 'a']);
    expect(rankNodes(parseDag(mixed)).get('c')).toBe(1); // no directed edges: a sink
    expect(focusSet(parseDag(mixed), 'b').edges.has('b--c')).toBe(false);
  });

  it('treats an undirected edge as the same edge both ways round', () => {
    const d = parseDag({
      nodes: ['a', 'b'],
      edges: [{ from: 'a', to: 'b', kind: 'undirected' }, { from: 'b', to: 'a', kind: 'undirected' }],
    });
    expect(validateDag(d)).toMatch(/duplicate edge/);
  });

  it('places pinned nodes inside the area, whole', () => {
    const d = parseDag(mixed);
    const L = layoutDag(d, rankNodes(d), 600, 300);
    expect(L.pinned).toBe(true);
    const a = L.pos.get('a')!;
    const c = L.pos.get('c')!;
    expect(a.x - L.nodeW / 2).toBeGreaterThanOrEqual(8);
    expect(c.x + L.nodeW / 2).toBeLessThanOrEqual(592);
    expect(a.y).toBe(c.y);
    // Room for the badge above the top row.
    expect(L.pos.get('b')!.y - L.nodeH / 2).toBeGreaterThanOrEqual(20);
  });

  it('clips free edges at node borders and points arrows at the target', () => {
    expect(boxExit({ x: 0, y: 0 }, 1, 0, 100, 40)).toEqual({ x: 50, y: 0 });
    expect(boxExit({ x: 0, y: 0 }, 0, -1, 100, 40)).toEqual({ x: 0, y: -20 });
    const g = freeEdgeGeometry({ x: 0, y: 0 }, { x: 300, y: 0 }, 100, 40, 0);
    expect(g.d).toBe('M53,0 Q150,0 247,0');
    expect(g.end).toEqual({ x: 247, y: 0 });
    expect(g.endDir.x).toBeCloseTo(1);
    expect(g.startDir.x).toBeCloseTo(-1);
    expect(arrowHead({ x: 10, y: 0 }, { x: 1, y: 0 }, 8)).toBe('M10,0 L2,4.4 L2,-4.4 Z');
  });

  it('uses the left-to-right cubic only for directed edges that run forwards', () => {
    const d = parseDag(wwr);
    const L = layoutDag(d, rankNodes(d), 800, 300);
    expect(layoutEdge(d.edges[0], L)!.d).toMatch(/ C/);
    const back = { ...d.edges[0], from: d.edges[0].to, to: d.edges[0].from };
    expect(layoutEdge(back, L)!.d).toMatch(/ Q/);
    expect(layoutEdge({ ...d.edges[0], kind: 'bidirected' }, L)!.d).toMatch(/ Q/);
  });

  it('tweens positions and starts new nodes at their targets', () => {
    const a = new Map([['p', { x: 0, y: 0 }]]);
    const b = new Map([
      ['p', { x: 100, y: 50 }],
      ['q', { x: 7, y: 7 }],
    ]);
    const mid = tweenPositions(a, b, 0.5);
    expect(mid.get('p')).toEqual({ x: 50, y: 25 });
    expect(mid.get('q')).toEqual({ x: 7, y: 7 });
  });
});
