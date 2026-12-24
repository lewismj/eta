/**
 * Timeline model (pure): lanes of spans over time, with point marks and
 * arrows between lanes. Parsing, validation, the time window, axis ticks
 * and what is in view. Rendering is in Timeline.tsx.
 *
 * Times are microseconds. With 'window the view shows the last `window`
 * microseconds up to the latest time in the data (or 'now), so a timeline
 * fed by a live trace scrolls as it grows.
 */

export interface TimelineLane {
  id: string;
  label: string;
  note: string;
}

export interface TimelineSpan {
  lane: string;
  start: number;
  end: number;
  /** Styling: '' | 'busy' | 'waiting' | 'error' | 'muted'. */
  tone: string;
  label: string;
}

export interface TimelineMark {
  lane: string;
  at: number;
  /** Shape: 'start' | 'end' | 'error' | 'link' | 'point'. */
  kind: string;
  label: string;
}

export interface TimelineArrow {
  from: string;
  to: string;
  at: number;
  label: string;
}

export interface TimelineSpec {
  lanes: TimelineLane[];
  spans: TimelineSpan[];
  marks: TimelineMark[];
  arrows: TimelineArrow[];
  /** Width of the view in microseconds, or null for everything. */
  window: number | null;
  /** End of the view, or null for the latest time in the data. */
  now: number | null;
  selected: string | null;
}

const str = (v: unknown, fallback = ''): string =>
  typeof v === 'string' ? v : typeof v === 'number' ? String(v) : fallback;
const num = (v: unknown): number | null => (typeof v === 'number' && Number.isFinite(v) ? v : null);
const rows = (v: unknown): Record<string, unknown>[] =>
  Array.isArray(v) ? v.filter((x): x is Record<string, unknown> => x !== null && typeof x === 'object') : [];

const SPAN_TONES = new Set(['', 'busy', 'waiting', 'error', 'muted']);
const MARK_KINDS = new Set(['start', 'end', 'error', 'link', 'point']);

export function parseTimeline(p: Record<string, unknown>): TimelineSpec {
  const lanes = (Array.isArray(p.lanes) ? p.lanes : []).map((l): TimelineLane => {
    if (l !== null && typeof l === 'object') {
      const r = l as Record<string, unknown>;
      const id = str(r.id);
      return { id, label: str(r.label, id), note: str(r.note) };
    }
    const id = str(l);
    return { id, label: id, note: '' };
  });
  const spans: TimelineSpan[] = [];
  for (const r of rows(p.spans)) {
    const start = num(r.start);
    const end = num(r.end);
    if (start === null || end === null) continue;
    const tone = str(r.tone);
    spans.push({
      lane: str(r.lane), start: Math.min(start, end), end: Math.max(start, end),
      tone: SPAN_TONES.has(tone) ? tone : '', label: str(r.label),
    });
  }
  const marks: TimelineMark[] = [];
  for (const r of rows(p.marks)) {
    const at = num(r.at);
    if (at === null) continue;
    const kind = str(r.kind, 'point');
    marks.push({ lane: str(r.lane), at, kind: MARK_KINDS.has(kind) ? kind : 'point', label: str(r.label) });
  }
  const arrows: TimelineArrow[] = [];
  for (const r of rows(p.arrows)) {
    const at = num(r.at);
    if (at === null) continue;
    arrows.push({ from: str(r.from), to: str(r.to), at, label: str(r.label) });
  }
  const window = num(p.window);
  const selected = p.selected;
  return {
    lanes, spans, marks, arrows,
    window: window !== null && window > 0 ? window : null,
    now: num(p.now),
    selected: typeof selected === 'string' || typeof selected === 'number' ? String(selected) : null,
  };
}

/** A problem that stops drawing, or null. */
export function validateTimeline(s: TimelineSpec): string | null {
  const ids = new Set<string>();
  for (const l of s.lanes) {
    if (!l.id) return 'a lane has no id';
    if (ids.has(l.id)) return `two lanes are called ${l.id}`;
    ids.add(l.id);
  }
  for (const sp of s.spans) if (!ids.has(sp.lane)) return `a span is on an unknown lane: ${sp.lane}`;
  for (const m of s.marks) if (!ids.has(m.lane)) return `a mark is on an unknown lane: ${m.lane}`;
  for (const a of s.arrows) {
    if (!ids.has(a.from) || !ids.has(a.to)) return `an arrow joins an unknown lane: ${a.from} to ${a.to}`;
  }
  return null;
}

/** The times in view, [start, end], with end > start. */
export function timeDomain(s: TimelineSpec): [number, number] {
  let lo = Infinity;
  let hi = -Infinity;
  for (const sp of s.spans) { lo = Math.min(lo, sp.start); hi = Math.max(hi, sp.end); }
  for (const m of s.marks) { lo = Math.min(lo, m.at); hi = Math.max(hi, m.at); }
  for (const a of s.arrows) { lo = Math.min(lo, a.at); hi = Math.max(hi, a.at); }
  if (s.now !== null) hi = s.now;
  if (!Number.isFinite(hi)) return [0, s.window ?? 1];
  if (s.window !== null) return [hi - s.window, hi];
  if (!Number.isFinite(lo)) lo = hi - 1;
  return hi > lo ? [lo, hi] : [lo, lo + 1];
}

/** A duration in microseconds as text: 850 µs, 12.5 ms, 3.2 s. */
export function formatDuration(us: number): string {
  const a = Math.abs(us);
  const trim = (x: number) => {
    const ax = Math.abs(x);
    const text = ax >= 100 ? x.toFixed(0) : ax >= 10 ? x.toFixed(1) : x.toFixed(2);
    return text.includes('.') ? text.replace(/\.?0+$/, '') : text;
  };
  if (a < 1000) return `${trim(us)} µs`;
  if (a < 1_000_000) return `${trim(us / 1000)} ms`;
  return `${trim(us / 1_000_000)} s`;
}

/** About `count` evenly spaced ticks on round values across [lo, hi]. */
export function timeTicks(lo: number, hi: number, count = 6): { at: number; label: string }[] {
  const span = hi - lo;
  if (!(span > 0)) return [];
  const raw = span / Math.max(1, count);
  const pow = 10 ** Math.floor(Math.log10(raw));
  const step = [1, 2, 5, 10].map((m) => m * pow).find((x) => x >= raw) ?? 10 * pow;
  const ticks: { at: number; label: string }[] = [];
  for (let t = Math.ceil(lo / step) * step; t <= hi + step * 1e-9; t += step) {
    ticks.push({ at: t, label: formatDuration(t) });
  }
  return ticks;
}

/** What is at least partly in [lo, hi]. */
export function inView(s: TimelineSpec, lo: number, hi: number) {
  return {
    spans: s.spans.filter((sp) => sp.end >= lo && sp.start <= hi),
    marks: s.marks.filter((m) => m.at >= lo && m.at <= hi),
    arrows: s.arrows.filter((a) => a.at >= lo && a.at <= hi),
  };
}
