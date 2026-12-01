/**
 * Causal DAG model (pure): parsing, validation, layered layout, edge
 * geometry and the change cascade. Rendering is in Dag.tsx.
 *
 * Layout is left to right. Ranks are "as late as possible" (a node sits one
 * column before its earliest child), so sinks share the last column and
 * sources sit next to what they feed. Order within a column comes from a few
 * barycenter sweeps, which is plenty for the small graphs a model explains.
 * When every node carries a position ('x and 'y, fractions of the area) the
 * graph is drawn where its nodes are pinned instead, so editing it never
 * moves a node.
 *
 * Edges are directed (the default), undirected (`--`, e.g. an unoriented
 * edge of a CPDAG) or bidirected (`<->`, a latent common cause). Only
 * directed edges take part in ranking, cycle checks, paths and cascades.
 */

export interface DagNode {
  id: string;
  label: string;
  /** Number (formatted with `format`), preformatted string, or none. */
  value: number | string | null;
  format: string;
  /** Styling role: 'driver' | 'latent' | 'control' | 'outcome' | ''. */
  group: string;
  note: string;
  /** Pinned position as fractions of the drawing area, or null. */
  x: number | null;
  y: number | null;
  /** Analysis state: 'conditioned' | 'intervened' | ''. */
  mark: string;
  /** Short text in a pill above the node (a role such as "X" or "do"). */
  badge: string;
}

export type EdgeKind = 'directed' | 'undirected' | 'bidirected';

export interface DagEdge {
  key: string;
  from: string;
  to: string;
  /** Signed strength; null draws a neutral structural edge. */
  weight: number | null;
  label: string;
  format: string;
  kind: EdgeKind;
  /** Highlight: 'open' | 'blocked' | 'causal' | 'removed' | 'muted' | ''. */
  tone: string;
}

export interface DagSpec {
  nodes: DagNode[];
  edges: DagEdge[];
  selected: string | null;
  /** Key of the selected edge (see edgeKey), or null. */
  selectedEdge: string | null;
  /** Draw arrowheads (always on for pinned layouts and mixed graphs). */
  arrows: boolean;
  /** Ids that may be clicked; null = all (when a handler is present). */
  selectable: Set<string> | null;
  format: string;
}

const text = (v: unknown, fallback = ''): string =>
  typeof v === 'string' ? v : typeof v === 'number' ? String(v) : fallback;

const rec = (v: unknown): Record<string, unknown> =>
  v !== null && typeof v === 'object' && !Array.isArray(v) ? (v as Record<string, unknown>) : {};

const num = (v: unknown): number | null => (typeof v === 'number' && Number.isFinite(v) ? v : null);

/** An edge's identity: `a->b`, `a--b` or `a<->b`. */
export const edgeKey = (from: string, to: string, kind: EdgeKind = 'directed'): string =>
  `${from}${kind === 'directed' ? '->' : kind === 'undirected' ? '--' : '<->'}${to}`;

const edgeKind = (v: unknown): EdgeKind =>
  v === 'undirected' || v === '--' ? 'undirected' : v === 'bidirected' || v === '<->' ? 'bidirected' : 'directed';

export const isDirected = (e: DagEdge): boolean => e.kind === 'directed';

export function parseDag(p: Record<string, unknown>): DagSpec {
  const format = text(p.format, 'num');
  const nodes = (Array.isArray(p.nodes) ? p.nodes : []).map((raw): DagNode => {
    if (typeof raw === 'string')
      return { id: raw, label: raw, value: null, format, group: '', note: '', x: null, y: null, mark: '', badge: '' };
    const r = rec(raw);
    const id = text(r.id);
    const v = r.value;
    return {
      id,
      label: text(r.label, id),
      value: typeof v === 'number' || typeof v === 'string' ? v : null,
      format: text(r.format, format),
      group: text(r.group),
      note: text(r.note),
      x: num(r.x),
      y: num(r.y),
      mark: text(r.mark),
      badge: text(r.badge),
    };
  });
  const edges = (Array.isArray(p.edges) ? p.edges : []).map((raw): DagEdge => {
    const r = rec(raw);
    const from = text(r.from);
    const to = text(r.to);
    const kind = edgeKind(r.kind);
    return {
      key: edgeKey(from, to, kind),
      from,
      to,
      weight: num(r.weight),
      label: text(r.label),
      format: text(r.format, 'num'),
      kind,
      tone: text(r.tone),
    };
  });
  const sel = p.selectable;
  return {
    nodes,
    edges,
    selected: typeof p.selected === 'string' ? p.selected : null,
    selectedEdge: typeof p['selected-edge'] === 'string' ? p['selected-edge'] : null,
    arrows: p.arrows === true || pinned(nodes) || edges.some((e) => e.kind !== 'directed'),
    selectable: Array.isArray(sel) ? new Set(sel.map((x) => text(x))) : null,
    format,
  };
}

/** True when every node has a pinned position. */
export function pinned(nodes: DagNode[]): boolean {
  return nodes.length > 0 && nodes.every((n) => n.x !== null && n.y !== null);
}

/** Kahn topological order, or null when the graph has a cycle. */
export function topoOrder(d: DagSpec): string[] | null {
  const indeg = new Map(d.nodes.map((n) => [n.id, 0]));
  const out = children(d);
  for (const e of d.edges) if (isDirected(e)) indeg.set(e.to, (indeg.get(e.to) ?? 0) + 1);
  const queue = d.nodes.filter((n) => indeg.get(n.id) === 0).map((n) => n.id);
  const order: string[] = [];
  while (queue.length) {
    const id = queue.shift()!;
    order.push(id);
    for (const c of out.get(id) ?? []) {
      const k = indeg.get(c)! - 1;
      indeg.set(c, k);
      if (k === 0) queue.push(c);
    }
  }
  return order.length === d.nodes.length ? order : null;
}

/** Problems that make the graph unrenderable (shown instead of it). */
export function validateDag(d: DagSpec): string | null {
  if (d.nodes.length === 0) return 'graph has no nodes';
  const ids = new Set<string>();
  for (const n of d.nodes) {
    if (!n.id) return 'every node needs an id';
    if (ids.has(n.id)) return `duplicate node id: ${n.id}`;
    ids.add(n.id);
  }
  const seen = new Set<string>();
  for (const e of d.edges) {
    if (!ids.has(e.from) || !ids.has(e.to)) return `edge ${e.from} → ${e.to} refers to an unknown node`;
    if (e.from === e.to) return `self-loop on ${e.from}`;
    if (seen.has(e.key)) return `duplicate edge ${e.from} → ${e.to}`;
    seen.add(e.key);
    // An undirected or bidirected edge is the same edge either way round.
    if (e.kind !== 'directed') seen.add(edgeKey(e.to, e.from, e.kind));
  }
  if (!topoOrder(d)) return 'graph has a cycle';
  return null;
}

/** Children along directed edges. */
export function children(d: DagSpec): Map<string, string[]> {
  const m = new Map<string, string[]>(d.nodes.map((n) => [n.id, []]));
  for (const e of d.edges) if (isDirected(e)) m.get(e.from)?.push(e.to);
  return m;
}

/** Parents along directed edges. */
export function parents(d: DagSpec): Map<string, string[]> {
  const m = new Map<string, string[]>(d.nodes.map((n) => [n.id, []]));
  for (const e of d.edges) if (isDirected(e)) m.get(e.to)?.push(e.from);
  return m;
}

/** ALAP ranks: rank = (longest path in graph) - (longest path from node to a sink). */
export function rankNodes(d: DagSpec): Map<string, number> {
  const order = topoOrder(d) ?? d.nodes.map((n) => n.id);
  const out = children(d);
  const height = new Map<string, number>();
  for (let i = order.length - 1; i >= 0; i--) {
    const id = order[i];
    let h = 0;
    for (const c of out.get(id) ?? []) h = Math.max(h, (height.get(c) ?? 0) + 1);
    height.set(id, h);
  }
  let top = 0;
  for (const h of height.values()) top = Math.max(top, h);
  return new Map(order.map((id) => [id, top - (height.get(id) ?? 0)]));
}

/** Nodes reachable from `ids` following edges forward (excluding `ids` unless reached). */
export function reach(next: Map<string, string[]>, ids: Iterable<string>): Set<string> {
  const seen = new Set<string>();
  const stack = [...ids];
  while (stack.length) {
    const id = stack.pop()!;
    for (const c of next.get(id) ?? []) {
      if (!seen.has(c)) {
        seen.add(c);
        stack.push(c);
      }
    }
  }
  return seen;
}

/** Columns of node ids, ordered to reduce crossings. */
export function orderColumns(d: DagSpec, ranks: Map<string, number>, sweeps = 4): string[][] {
  let n = 0;
  for (const r of ranks.values()) n = Math.max(n, r + 1);
  const cols: string[][] = Array.from({ length: n }, () => []);
  for (const node of d.nodes) cols[ranks.get(node.id) ?? 0].push(node.id);
  const pos = new Map<string, number>();
  const index = () => cols.forEach((c) => c.forEach((id, i) => pos.set(id, (i + 0.5) / c.length)));
  index();
  const ins = parents(d);
  const outs = children(d);
  const sortBy = (col: string[], nb: Map<string, string[]>) => {
    const key = new Map(
      col.map((id) => {
        const xs = nb.get(id) ?? [];
        return [id, xs.length ? xs.reduce((a, x) => a + (pos.get(x) ?? 0), 0) / xs.length : pos.get(id)!];
      }),
    );
    col.sort((a, b) => key.get(a)! - key.get(b)!); // stable: ties keep input order
  };
  for (let s = 0; s < sweeps; s++) {
    for (let r = 1; r < n; r++) {
      sortBy(cols[r], ins);
      index();
    }
    for (let r = n - 2; r >= 0; r--) {
      sortBy(cols[r], outs);
      index();
    }
  }
  return cols;
}

export interface Point {
  x: number;
  y: number;
}

export interface DagLayout {
  pos: Map<string, Point>;
  nodeW: number;
  nodeH: number;
  columns: number;
  /** Each node's label as one line, or two when it is too wide for the node. */
  lines: Map<string, string[]>;
  /** True when positions came from the nodes ('x 'y) rather than ranks. */
  pinned: boolean;
}

/** Space kept between columns so an edge label ("β 2.91") sits clear of the nodes. */
export const DAG_GAP_MIN = 52;
/** Approximate width of one node-label character (11px uppercase, tracked). */
export const DAG_LABEL_CHAR_W = 7.4;
const NODE_W_MIN = 72;
const NODE_W_MAX = 150;

/**
 * A label as one line when it fits `width`, else split at the space nearest
 * its middle into two (a label without spaces stays one line).
 */
export function labelLines(label: string, width: number, charW = DAG_LABEL_CHAR_W): string[] {
  if (label.length * charW <= width) return [label];
  let best = -1;
  for (let i = 0; i < label.length; i++) {
    if (label[i] === ' ' && (best < 0 || Math.abs(i - label.length / 2) < Math.abs(best - label.length / 2))) best = i;
  }
  return best < 0 ? [label] : [label.slice(0, best), label.slice(best + 1)];
}

/**
 * Pixel positions (node centres) inside a w × h box. Nodes shrink (down to
 * a minimum) before the gaps between columns do, so edge labels never land
 * on a node; labels too wide for the node wrap onto a second line, and the
 * nodes grow taller only when one does.
 */
export function layoutDag(d: DagSpec, ranks: Map<string, number>, w: number, h: number): DagLayout {
  if (pinned(d.nodes)) return layoutPinned(d, w, h);
  const cols = orderColumns(d, ranks);
  const k = Math.max(1, cols.length);
  const pad = 8;
  const inner = w - 2 * pad;
  // Leave ~45% of each column for edges, and never less than DAG_GAP_MIN.
  const byShare = inner / (k * 1.45);
  const byGap = k > 1 ? (inner - (k - 1) * DAG_GAP_MIN) / k : inner;
  const nodeW = Math.round(Math.max(NODE_W_MIN, Math.min(NODE_W_MAX, byShare, byGap)));
  const lines = new Map<string, string[]>();
  for (const n of d.nodes) lines.set(n.id, labelLines(n.label.toUpperCase(), nodeW - 14));
  const wrapped = [...lines.values()].some((l) => l.length > 1);
  const nodeH = wrapped ? 58 : 46;
  const pos = new Map<string, Point>();
  const x0 = pad + nodeW / 2;
  const x1 = w - pad - nodeW / 2;
  cols.forEach((col, r) => {
    const x = k === 1 ? w / 2 : x0 + ((x1 - x0) * r) / (k - 1);
    const slot = (h - 2 * pad) / col.length;
    col.forEach((id, i) => pos.set(id, { x: Math.round(x), y: Math.round(pad + slot * (i + 0.5)) }));
  });
  return { pos, nodeW, nodeH, columns: k, lines, pinned: false };
}

/**
 * Pinned layout: each node's 'x and 'y (0..1) place its centre inside the
 * area, keeping whole nodes (and a badge above them) in view. Node width
 * comes from the number of distinct columns, as in the layered layout.
 */
export function layoutPinned(d: DagSpec, w: number, h: number): DagLayout {
  const k = Math.max(1, new Set(d.nodes.map((n) => Math.round((n.x ?? 0) * 20))).size);
  const inner = w - 16;
  const byShare = inner / (k * 1.45);
  const byGap = k > 1 ? (inner - (k - 1) * DAG_GAP_MIN) / k : inner;
  const nodeW = Math.round(Math.max(NODE_W_MIN, Math.min(NODE_W_MAX, byShare, byGap)));
  const lines = new Map<string, string[]>();
  for (const n of d.nodes) lines.set(n.id, labelLines(n.label.toUpperCase(), nodeW - 14));
  const nodeH = [...lines.values()].some((l) => l.length > 1) ? 58 : 46;
  const padX = 8 + nodeW / 2;
  const padTop = 8 + nodeH / 2 + 14;
  const padBottom = 8 + nodeH / 2;
  const pos = new Map<string, Point>();
  for (const n of d.nodes) {
    const fx = Math.min(1, Math.max(0, n.x ?? 0.5));
    const fy = Math.min(1, Math.max(0, n.y ?? 0.5));
    pos.set(n.id, {
      x: Math.round(padX + fx * Math.max(0, w - 2 * padX)),
      y: Math.round(padTop + fy * Math.max(0, h - padTop - padBottom)),
    });
  }
  return { pos, nodeW, nodeH, columns: k, lines, pinned: true };
}

export interface EdgeGeometry {
  d: string;
  mid: Point;
  /** Where the edge meets its target, and the unit direction it arrives in. */
  end: Point;
  endDir: Point;
  /** Where it leaves its source, and the unit direction pointing back out of it. */
  start: Point;
  startDir: Point;
}

/** Cubic from the right side of `a` to the left side of `b`. */
export function edgeGeometry(a: Point, b: Point, nodeW: number): EdgeGeometry {
  const p0 = { x: a.x + nodeW / 2, y: a.y };
  const p3 = { x: b.x - nodeW / 2, y: b.y };
  const dx = Math.max(24, (p3.x - p0.x) * 0.5);
  const p1 = { x: p0.x + dx, y: p0.y };
  const p2 = { x: p3.x - dx, y: p3.y };
  const mid = {
    x: (p0.x + 3 * p1.x + 3 * p2.x + p3.x) / 8,
    y: (p0.y + 3 * p1.y + 3 * p2.y + p3.y) / 8,
  };
  return {
    d: `M${p0.x},${p0.y} C${p1.x},${p1.y} ${p2.x},${p2.y} ${p3.x},${p3.y}`,
    mid,
    end: p3,
    endDir: { x: 1, y: 0 },
    start: p0,
    startDir: { x: -1, y: 0 },
  };
}

/** Where the ray from the centre of a w × h box along (dx, dy) leaves it. */
export function boxExit(c: Point, dx: number, dy: number, w: number, h: number): Point {
  const sx = dx === 0 ? Infinity : w / 2 / Math.abs(dx);
  const sy = dy === 0 ? Infinity : h / 2 / Math.abs(dy);
  const s = Math.min(sx, sy);
  return { x: c.x + dx * s, y: c.y + dy * s };
}

const r1 = (v: number) => Math.round(v * 10) / 10;

/**
 * An edge between two nodes anywhere: a gentle arc (`bend` is the sideways
 * offset of the control point as a share of the length) from border to
 * border. Used for pinned layouts and for edges that do not run left to right.
 */
export function freeEdgeGeometry(a: Point, b: Point, nodeW: number, nodeH: number, bend = 0.12): EdgeGeometry {
  const dx = b.x - a.x;
  const dy = b.y - a.y;
  const len = Math.hypot(dx, dy) || 1;
  const ux = dx / len;
  const uy = dy / len;
  // Control point: off the midpoint, to the left of the direction of travel.
  const c = { x: (a.x + b.x) / 2 - uy * len * bend, y: (a.y + b.y) / 2 + ux * len * bend };
  const toward = (p: Point) => {
    const vx = c.x - p.x;
    const vy = c.y - p.y;
    const l = Math.hypot(vx, vy) || 1;
    return { x: vx / l, y: vy / l };
  };
  const da = toward(a);
  const db = toward(b);
  const p0 = boxExit(a, da.x, da.y, nodeW + 6, nodeH + 6);
  const p2 = boxExit(b, db.x, db.y, nodeW + 6, nodeH + 6);
  return {
    d: `M${r1(p0.x)},${r1(p0.y)} Q${r1(c.x)},${r1(c.y)} ${r1(p2.x)},${r1(p2.y)}`,
    mid: { x: r1((p0.x + 2 * c.x + p2.x) / 4), y: r1((p0.y + 2 * c.y + p2.y) / 4) },
    end: { x: r1(p2.x), y: r1(p2.y) },
    endDir: { x: -db.x, y: -db.y },
    start: { x: r1(p0.x), y: r1(p0.y) },
    startDir: { x: -da.x, y: -da.y },
  };
}

/** Geometry of one edge in a layout: a left-to-right cubic where it fits, else an arc. */
export function layoutEdge(e: DagEdge, L: DagLayout): EdgeGeometry | null {
  const a = L.pos.get(e.from);
  const b = L.pos.get(e.to);
  if (!a || !b) return null;
  if (e.kind === 'bidirected') return freeEdgeGeometry(a, b, L.nodeW, L.nodeH, 0.28);
  if (L.pinned || e.kind !== 'directed' || b.x - a.x < L.nodeW + 12) return freeEdgeGeometry(a, b, L.nodeW, L.nodeH);
  return edgeGeometry(a, b, L.nodeW);
}

/** A filled arrowhead with its tip at `tip`, pointing along `dir` (a unit vector). */
export function arrowHead(tip: Point, dir: Point, size = 8): string {
  const bx = tip.x - dir.x * size;
  const by = tip.y - dir.y * size;
  const hw = size * 0.55;
  return `M${r1(tip.x)},${r1(tip.y)} L${r1(bx - dir.y * hw)},${r1(by + dir.x * hw)} L${r1(bx + dir.y * hw)},${r1(by - dir.x * hw)} Z`;
}

/** Positions a share `t` (0..1) of the way from `a` to `b`; new ids start at their target. */
export function tweenPositions(a: Map<string, Point>, b: Map<string, Point>, t: number): Map<string, Point> {
  const out = new Map<string, Point>();
  for (const [id, q] of b) {
    const p = a.get(id);
    out.set(id, p ? { x: p.x + (q.x - p.x) * t, y: p.y + (q.y - p.y) * t } : q);
  }
  return out;
}

export function maxAbsWeight(edges: DagEdge[]): number {
  let m = 0;
  for (const e of edges) if (e.weight !== null) m = Math.max(m, Math.abs(e.weight));
  return m;
}

/** Stroke width: structural edges are thin; weighted edges scale with |w|. */
export function edgeWidth(e: DagEdge, maxAbs: number): number {
  if (e.weight === null) return 1.25;
  return maxAbs > 0 ? 1.25 + 3.75 * Math.min(1, Math.abs(e.weight) / maxAbs) : 1.25;
}

/** Flow animation period: stronger edges flow faster. */
export function flowSeconds(e: DagEdge, maxAbs: number): number {
  const s = e.weight === null || maxAbs === 0 ? 0 : Math.min(1, Math.abs(e.weight) / maxAbs);
  return 2.6 - 1.7 * s;
}

export const edgeSign = (e: DagEdge): 'pos' | 'neg' | 'neutral' =>
  e.weight === null || e.weight === 0 ? 'neutral' : e.weight > 0 ? 'pos' : 'neg';

export function numericValues(d: DagSpec): Map<string, number> {
  const m = new Map<string, number>();
  for (const n of d.nodes) if (typeof n.value === 'number' && Number.isFinite(n.value)) m.set(n.id, n.value);
  return m;
}

export interface Cascade {
  /** Node id -> start delay (ms) of its pulse. */
  nodes: Map<string, number>;
  /** Edge key -> [delay, duration] (ms) of the surge travelling along it. */
  edges: Map<string, [number, number]>;
  /** Relative change of nodes whose own value moved (absent when prev was 0). */
  deltas: Map<string, number>;
}

const moved = (a: number | undefined, b: number | undefined): boolean =>
  a === undefined || b === undefined ? a !== b : Math.abs(a - b) > 1e-9 * Math.max(1, Math.abs(a));

/**
 * What lights up when values change: every node whose value moved, plus
 * everything downstream of it, timed by column so the pulse visibly travels
 * along the edges (each surge arrives as its target lights).
 */
export function cascade(
  prev: Map<string, number>,
  next: Map<string, number>,
  d: DagSpec,
  ranks: Map<string, number>,
  stepMs: number,
): Cascade {
  const changed = d.nodes.map((n) => n.id).filter((id) => moved(prev.get(id), next.get(id)));
  const result: Cascade = { nodes: new Map(), edges: new Map(), deltas: new Map() };
  if (changed.length === 0) return result;
  const lit = reach(children(d), changed);
  changed.forEach((id) => lit.add(id));
  const r0 = Math.min(...changed.map((id) => ranks.get(id) ?? 0));
  for (const id of lit) result.nodes.set(id, ((ranks.get(id) ?? 0) - r0) * stepMs);
  for (const e of d.edges) {
    if (!isDirected(e) || !lit.has(e.from) || !lit.has(e.to)) continue;
    const span = Math.max(1, (ranks.get(e.to) ?? 0) - (ranks.get(e.from) ?? 0));
    result.edges.set(e.key, [result.nodes.get(e.from)!, span * stepMs]);
  }
  for (const id of changed) {
    const a = prev.get(id);
    const b = next.get(id);
    if (a !== undefined && b !== undefined && a !== 0) result.deltas.set(id, (b - a) / Math.abs(a));
  }
  return result;
}

/** Nodes and edges on any directed path through `id` (for hover focus). */
export function focusSet(d: DagSpec, id: string): { nodes: Set<string>; edges: Set<string> } {
  const down = reach(children(d), [id]);
  const up = reach(parents(d), [id]);
  const nodes = new Set([id, ...down, ...up]);
  const edges = new Set<string>();
  for (const e of d.edges) {
    if (!isDirected(e)) continue;
    const upstream = (e.from === id || up.has(e.from)) && (e.to === id || up.has(e.to));
    const downstream = (e.from === id || down.has(e.from)) && (e.to === id || down.has(e.to));
    if (upstream || downstream) edges.add(e.key);
  }
  return { nodes, edges };
}
