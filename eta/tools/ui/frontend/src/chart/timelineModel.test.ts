import { describe, expect, it } from 'vitest';
import { formatDuration, inView, parseTimeline, timeDomain, timeTicks, validateTimeline } from './timelineModel';

const spec = (extra: Record<string, unknown> = {}) =>
  parseTimeline({
    lanes: ['a', { id: 'b', label: 'Bee', note: 'the b actor' }],
    spans: [{ lane: 'a', start: 100, end: 400, tone: 'busy', label: 'run' }, { lane: 'b', start: 500, end: 900 }],
    marks: [{ lane: 'b', at: 950, kind: 'error', label: 'boom' }, { lane: 'a', at: 10, kind: 'bogus' }],
    arrows: [{ from: 'a', to: 'b', at: 300, label: '12 bytes' }],
    ...extra,
  });

describe('timelineModel', () => {
  it('parses lanes given as ids or maps, and keeps unknown kinds harmless', () => {
    const s = spec();
    expect(s.lanes).toEqual([
      { id: 'a', label: 'a', note: '' },
      { id: 'b', label: 'Bee', note: 'the b actor' },
    ]);
    expect(s.spans[0]).toEqual({ lane: 'a', start: 100, end: 400, tone: 'busy', label: 'run' });
    expect(s.marks[1].kind).toBe('point');
    expect(validateTimeline(s)).toBeNull();
  });

  it('turns away items on unknown lanes and repeated lane ids', () => {
    expect(validateTimeline(spec({ arrows: [{ from: 'a', to: 'zz', at: 1 }] }))).toMatch(/unknown lane/);
    expect(validateTimeline(spec({ lanes: ['a', 'a'] }))).toMatch(/two lanes/);
  });

  it('spans the data, or the last window up to the latest time or now', () => {
    expect(timeDomain(spec())).toEqual([10, 950]);
    expect(timeDomain(spec({ window: 200 }))).toEqual([750, 950]);
    expect(timeDomain(spec({ window: 200, now: 2000 }))).toEqual([1800, 2000]);
    expect(timeDomain(parseTimeline({ lanes: ['a'] }))).toEqual([0, 1]);
  });

  it('keeps only what is in view', () => {
    const v = inView(spec(), 450, 960);
    expect(v.spans.map((s) => s.lane)).toEqual(['b']);
    expect(v.marks.map((m) => m.at)).toEqual([950]);
    expect(v.arrows).toEqual([]);
  });

  it('writes durations in the unit that reads best', () => {
    expect(formatDuration(850)).toBe('850 µs');
    expect(formatDuration(100)).toBe('100 µs');
    expect(formatDuration(12_500)).toBe('12.5 ms');
    expect(formatDuration(3_200_000)).toBe('3.2 s');
    expect(formatDuration(0)).toBe('0 µs');
  });

  it('puts ticks on round values', () => {
    const ticks = timeTicks(0, 1000, 5);
    expect(ticks.map((t) => t.at)).toEqual([0, 200, 400, 600, 800, 1000]);
    expect(ticks[1].label).toBe('200 µs');
    expect(timeTicks(5, 5)).toEqual([]);
  });
});
