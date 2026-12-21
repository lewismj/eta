/**
 * The dial's arithmetic: positions on its arc (0 to 1), values, and what may
 * be typed into its box. Shared by dial.tsx and its tests.
 */

export type DialScale = {
  min: number;
  max: number;
  step: number;
  /** Whole numbers only. */
  whole: boolean;
  /** Typed values must be multiples of `step` too. */
  strict: boolean;
  /** Equal turns multiply equally (needs min > 0). */
  log: boolean;
};

// Steps such as 0.1 are not exact in binary: round to 12 figures.
const tidy = (v: number) => Number(v.toPrecision(12));

/** The number as the box shows it: no float noise such as 0.30000000000000004. */
export const show = (v: number) => String(tidy(v));

/** Where `v` is on the arc, from 0 (min) to 1 (max). */
export function toPos(v: number, s: DialScale): number {
  const x = Math.min(s.max, Math.max(s.min, v));
  if (s.max === s.min) return 0;
  return s.log ? Math.log(x / s.min) / Math.log(s.max / s.min) : (x - s.min) / (s.max - s.min);
}

/** The value at `pos`. On a log dial, two significant figures: 130, not 127. */
export function toValue(pos: number, s: DialScale): number {
  if (!s.log) return s.min + pos * (s.max - s.min);
  return Number((s.min * (s.max / s.min) ** pos).toPrecision(2));
}

/** The nearest step to `v`, in range. Steps are multiples of `step`. */
export function clean(v: number, s: DialScale): number {
  const onStep = s.step > 0 ? tidy(Math.round(tidy(v / s.step)) * s.step) : v;
  const whole = s.whole ? Math.round(onStep) : onStep;
  return Math.min(s.max, Math.max(s.min, whole));
}

/** What may be typed, in words: "1 to 100, a whole number". */
export function allowed(s: DialScale): string {
  const kind = s.strict ? `, in steps of ${show(s.step)}` : s.whole ? ', a whole number' : '';
  return `${show(s.min)} to ${show(s.max)}${kind}`;
}

/** What is wrong with the typed text, or '' when it may be sent. */
export function problem(text: string, s: DialScale): string {
  const v = Number(text);
  const steps = v / s.step;
  const ok =
    /^[+-]?(\d+\.?\d*|\.\d+)$/.test(text) &&
    v >= s.min &&
    v <= s.max &&
    (!s.whole || Number.isInteger(v)) &&
    (!s.strict || Math.abs(steps - Math.round(steps)) < 1e-9);
  return ok ? '' : `Enter ${allowed(s)}.`;
}

/** The scale from a node's props, with the defaults std.ui's ui:dial uses. */
export function scaleOf(p: Record<string, unknown>): DialScale {
  const num = (v: unknown, d: number) => (typeof v === 'number' && Number.isFinite(v) ? v : d);
  const min = num(p.min, 0);
  const max = Math.max(min, num(p.max, 1));
  const whole = p.whole === true;
  const step = num(p.step, whole ? 1 : (max - min) / 100);
  return { min, max, step: step > 0 ? step : 1, whole, strict: p.strict === true, log: p.log === true && min > 0 };
}
