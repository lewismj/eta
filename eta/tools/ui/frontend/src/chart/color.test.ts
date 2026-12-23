import { readFileSync } from 'node:fs';
import { describe, expect, it } from 'vitest';
import {
  CATEGORICAL, divergingScale, heatScale, hexToRgb, oklabToRgb, rampAt, rgbToHex, rgbToOklab, sequentialScale, seriesColor,
  symmetricExtent, type Theme,
} from './color';

const lightness = (hex: string) => rgbToOklab(hexToRgb(hex))[0];

describe('hex and OKLab conversions', () => {
  it('round-trips hex', () => {
    for (const hex of ['#000000', '#ffffff', '#3987e5', '#e66767', '#1a1a19']) {
      expect(rgbToHex(hexToRgb(hex))).toBe(hex);
    }
    expect(hexToRgb('#abc')).toEqual(hexToRgb('#aabbcc'));
  });
  it('round-trips through OKLab', () => {
    for (const hex of Object.values(CATEGORICAL).flat()) {
      expect(rgbToHex(oklabToRgb(rgbToOklab(hexToRgb(hex))))).toBe(hex);
    }
  });
  it('OKLab lightness of white is 1 and black is 0', () => {
    expect(rgbToOklab([1, 1, 1])[0]).toBeCloseTo(1, 3);
    expect(rgbToOklab([0, 0, 0])[0]).toBeCloseTo(0, 6);
  });
});

describe('rampAt', () => {
  it('hits the end stops exactly and clamps outside [0, 1]', () => {
    expect(rgbToHex(rampAt(['#000000', '#ffffff'], 0))).toBe('#000000');
    expect(rgbToHex(rampAt(['#000000', '#ffffff'], 1))).toBe('#ffffff');
    expect(rgbToHex(rampAt(['#000000', '#ffffff'], -3))).toBe('#000000');
    expect(rgbToHex(rampAt(['#000000', '#ffffff'], 9))).toBe('#ffffff');
  });
  it('passes through interior stops', () => {
    const stops = ['#000000', '#3987e5', '#ffffff'];
    expect(rgbToHex(rampAt(stops, 0.5))).toBe('#3987e5');
  });
});

describe('heatScale', () => {
  it('spans indigo to yellow with lightness rising in every theme', () => {
    const s = heatScale(0, 10, 'classic-dark');
    expect(rgbToHex(s.color(0))).toBe('#41049d');
    expect(rgbToHex(s.color(10))).toBe('#f0f921');
    const ls = s.legend(9).map(lightness);
    for (let i = 1; i < ls.length; i++) expect(ls[i]).toBeGreaterThan(ls[i - 1]);
  });
  it('handles a zero-width domain and clamps outside it', () => {
    const s = heatScale(5, 5);
    expect(s.color(5).every(Number.isFinite)).toBe(true);
    expect(rgbToHex(heatScale(0, 1, 'classic-light').color(-3))).toBe('#41049d');
  });
});

describe('sequentialScale', () => {
  it('dark theme: magnitude increases lightness (low values recede)', () => {
    const s = sequentialScale(0, 10, 'classic-dark');
    const ls = s.legend(7).map(lightness);
    for (let i = 1; i < ls.length; i++) expect(ls[i]).toBeGreaterThan(ls[i - 1]);
  });
  it('light theme: magnitude decreases lightness', () => {
    const s = sequentialScale(0, 10, 'classic-light');
    const ls = s.legend(7).map(lightness);
    for (let i = 1; i < ls.length; i++) expect(ls[i]).toBeLessThan(ls[i - 1]);
  });
  it('handles a zero-width domain', () => {
    const s = sequentialScale(5, 5);
    expect(() => s.color(5)).not.toThrow();
  });
});

describe('divergingScale', () => {
  const d = divergingScale(-1, 0, 1, 'classic-dark');
  it('midpoint is the neutral grey', () => {
    expect(rgbToHex(d.color(0))).toBe('#3a4048');
  });
  it('poles are the light ends of the blue and red ramps', () => {
    expect(rgbToHex(d.color(-1))).toBe('#9ec5f4');
    expect(rgbToHex(d.color(1))).toBe('#f3ada9');
  });
  it('saturates beyond the domain and is neutral for NaN', () => {
    expect(rgbToHex(d.color(-5))).toBe('#9ec5f4');
    expect(rgbToHex(d.color(5))).toBe('#f3ada9');
    expect(rgbToHex(d.color(NaN))).toBe('#3a4048');
  });
  const lightness = (s: typeof d, v: number) => rgbToOklab(s.color(v))[0];
  it('dark arms brighten steadily away from the midpoint', () => {
    for (const sign of [1, -1]) {
      let prev = lightness(d, 0);
      for (let i = 1; i <= 20; i++) {
        const L = lightness(d, (sign * i) / 20);
        expect(L).toBeGreaterThan(prev);
        prev = L;
      }
    }
  });
  it('values bunched high in an arm stay distinguishable', () => {
    // Correlations of 0.6 and 0.9 must differ by a visible lightness step.
    expect(lightness(d, 0.9) - lightness(d, 0.6)).toBeGreaterThan(0.1);
  });
  it('equal distances from the midpoint get equal lightness on both arms', () => {
    for (const v of [0.25, 0.5, 0.75, 1]) {
      expect(lightness(d, v)).toBeCloseTo(lightness(d, -v), 2);
    }
  });
  it('light theme uses the light midpoint and darkens toward the poles', () => {
    const l = divergingScale(-2, 0, 2, 'classic-light');
    expect(rgbToHex(l.color(0))).toBe('#f0efec');
    expect(rgbToHex(l.color(2))).toBe('#64181c');
    expect(rgbToHex(l.color(-2))).toBe('#0d366b');
    expect(lightness(l, 1)).toBeLessThan(lightness(l, 0.5));
  });
  it('legend runs from negative pole to positive pole', () => {
    const stops = d.legend(5);
    expect(stops[0]).toBe('#9ec5f4');
    expect(stops[2]).toBe('#3a4048');
    expect(stops[4]).toBe('#f3ada9');
  });
});

describe('categorical slots', () => {
  it('are the validated palette in fixed order', () => {
    expect(seriesColor(0, 'classic-dark')).toBe('#3987e5');
    expect(seriesColor(1, 'classic-dark')).toBe('#d95926');
    expect(seriesColor(0, 'classic-light')).toBe('#2a78d6');
    expect(seriesColor(0)).toBe(CATEGORICAL['sumi-dark'][0]);
  });
  it('never generate a ninth colour', () => {
    expect(seriesColor(8)).toBe(CATEGORICAL['sumi-dark'][7]);
    expect(seriesColor(-1)).toBe(CATEGORICAL['sumi-dark'][0]);
  });
});

describe('symmetricExtent', () => {
  it('is the largest absolute finite value', () => {
    expect(symmetricExtent([-3, 1, 2, NaN])).toBe(3);
    expect(symmetricExtent([])).toBe(1);
  });
});

describe('Sumi', () => {
  const contrast = (a: string, b: string) => {
    const lum = (hex: string) => {
      const [r, g, b2] = hexToRgb(hex).map((c) => (c <= 0.04045 ? c / 12.92 : ((c + 0.055) / 1.055) ** 2.4));
      return 0.2126 * r + 0.7152 * g + 0.0722 * b2;
    };
    const [hi, lo] = [lum(a), lum(b)].sort((x, y) => y - x);
    return (hi + 0.05) / (lo + 0.05);
  };
  it("has series that stand out from its planes, on light better than Classic's", () => {
    for (const c of CATEGORICAL['sumi-dark']) expect(contrast(c, '#222522')).toBeGreaterThan(4);
    for (const c of CATEGORICAL['sumi-light']) expect(contrast(c, '#f3eee2')).toBeGreaterThan(2.6);
  });
  it.each(['sumi-dark', 'sumi-light'] as Theme[])('%s: both arms move steadily from the middle, equally far', (theme) => {
    const d = divergingScale(-1, 0, 1, theme);
    const L = (v: number) => rgbToOklab(d.color(v))[0];
    const away = theme === 'sumi-dark' ? 1 : -1;
    for (const sign of [1, -1]) {
      for (let i = 1; i <= 20; i++) expect(away * (L((sign * i) / 20) - L((sign * (i - 1)) / 20))).toBeGreaterThan(0);
    }
    for (const v of [0.25, 0.5, 0.75, 1]) expect(L(v)).toBeCloseTo(L(-v), 2);
  });
  it('heat rises in lightness', () => {
    const ls = heatScale(0, 1, 'sumi-dark').legend(19).map(lightness);
    for (let i = 1; i < ls.length; i++) expect(ls[i]).toBeGreaterThan(ls[i - 1]);
  });
});

describe('the --series-* tokens', () => {
  const css = (file: string) => readFileSync(new URL(`../${file}`, import.meta.url), 'utf8');
  const series = (text: string) => [...text.matchAll(/--series-[1-8]: (#[0-9a-f]{6});/g)].map((m) => m[1]);
  it.each([['sumi.css', 'sumi'], ['theme.css', 'classic']] as const)('of %s are the palette', (file, look) => {
    expect(series(css(file))).toEqual([...CATEGORICAL[`${look}-dark`], ...CATEGORICAL[`${look}-light`]]);
  });
});
