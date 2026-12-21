import { describe, expect, it } from 'vitest';
import { allowed, clean, problem, scaleOf, show, toPos, toValue } from './dialScale';

const lin = scaleOf({ min: 0, max: 200, step: 5 });
const log = scaleOf({ min: 1, max: 4096, step: 1, whole: true, log: true });

describe('dial scale', () => {
  it('maps values to the arc and back', () => {
    expect(toPos(0, lin)).toBe(0);
    expect(toPos(100, lin)).toBe(0.5);
    expect(toPos(500, lin)).toBe(1);
    expect(toValue(0.25, lin)).toBe(50);
  });

  it('a log dial multiplies equally for equal turns, to two figures', () => {
    expect(toPos(64, log)).toBeCloseTo(0.5, 12);
    expect(toValue(0.5, log)).toBe(64);
    expect(toValue(0.51, log)).toBe(70);
  });

  it('cleans to the nearest step, in range, and to whole numbers', () => {
    expect(clean(12.4, lin)).toBe(10);
    expect(clean(-3, lin)).toBe(0);
    expect(clean(0.30000000000000004, scaleOf({ min: 0, max: 1, step: 0.1 }))).toBe(0.3);
    expect(clean(2.6, scaleOf({ min: 0, max: 10, step: 0.5, whole: true }))).toBe(3);
  });

  it('says what may be typed, and what is wrong', () => {
    expect(allowed(scaleOf({ min: 1, max: 100, step: 1, whole: true }))).toBe('1 to 100, a whole number');
    const strict = scaleOf({ min: 0, max: 1000, step: 50, whole: true, strict: true });
    expect(allowed(strict)).toBe('0 to 1000, in steps of 50');
    expect(problem('250', strict)).toBe('');
    expect(problem('30', strict)).toBe('Enter 0 to 1000, in steps of 50.');
    expect(problem('abc', lin)).not.toBe('');
    expect(problem('201', lin)).not.toBe('');
  });

  it('shows numbers without float noise', () => {
    expect(show(0.1 + 0.2)).toBe('0.3');
  });

  it('defaults: 0 to 1 in hundredths; whole dials step by 1; log needs min above 0', () => {
    expect(scaleOf({})).toMatchObject({ min: 0, max: 1, step: 0.01 });
    expect(scaleOf({ min: 0, max: 10, whole: true }).step).toBe(1);
    expect(scaleOf({ min: 0, max: 10, log: true }).log).toBe(false);
  });
});
