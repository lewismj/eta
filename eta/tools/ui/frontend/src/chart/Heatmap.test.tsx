// @vitest-environment jsdom
import { cleanup, fireEvent, render, screen } from '@solidjs/testing-library';
import { afterEach, describe, expect, it } from 'vitest';
import { captureSent, n } from '../testing';
import { applyTheme } from '../theme';
import { Heatmap } from './Heatmap';

afterEach(cleanup);

const node = (extra: Record<string, unknown> = {}) =>
  n('heatmap', {
    title: 'WWR elasticity',
    rows: ['CP-01', 'CP-02'],
    cols: ['oil', 'usd-10y', 'eur-usd'],
    values: [0.5, -0.2, 0, 2.9, 0.1, -1.5],
    format: 'num',
    'on-select': { $h: 'r/h#on-select' },
    ...extra,
  });

const rgb = (hex: string) => {
  const v = parseInt(hex.slice(1), 16);
  return `rgb(${(v >> 16) & 255}, ${(v >> 8) & 255}, ${v & 255})`;
};

describe('Heatmap', () => {
  it('renders one cell per value with row and column headers', () => {
    render(() => <Heatmap node={node()} />);
    expect(screen.getAllByRole('gridcell')).toHaveLength(6);
    expect(screen.getAllByRole('columnheader').map((e) => e.textContent)).toEqual(['oil', 'usd-10y', 'eur-usd']);
    expect(screen.getAllByRole('rowheader').map((e) => e.textContent)).toEqual(['CP-01', 'CP-02']);
  });

  it('colours zero neutral and the extremes with the diverging poles, in either theme', () => {
    applyTheme('classic-dark');
    render(() => <Heatmap node={node()} />);
    const cell = (r: number, c: number) => document.querySelector(`[data-row="${r}"][data-col="${c}"]`) as HTMLElement;
    expect(cell(0, 2).style.background).toBe(rgb('#3a4048'));
    expect(cell(1, 0).style.background).toBe(rgb('#f3ada9'));
    applyTheme('sumi-dark');
    expect(cell(0, 2).style.background).toBe(rgb('#373b37'));
    expect(cell(1, 0).style.background).toBe(rgb('#e5b798'));
  });

  it('a dense grid labels only some columns but names every one for screen readers', () => {
    const cols = Array.from({ length: 48 }, (_, i) => `c${i}`);
    render(() => <Heatmap node={node({ rows: ['r'], cols, values: cols.map((_, i) => i), 'show-values': true })} />);
    const heads = screen.getAllByRole('columnheader');
    expect(heads).toHaveLength(48);
    expect(heads.filter((h) => h.textContent !== '').map((h) => h.textContent)).toEqual(
      ['c0', 'c4', 'c8', 'c12', 'c16', 'c20', 'c24', 'c28', 'c32', 'c36', 'c40', 'c44']);
    expect(heads[5].getAttribute('aria-label')).toBe('c5');
    expect(document.querySelector('.heatmap-grid.dense')).toBeTruthy();
    // No numbers printed in cells a few pixels wide.
    expect(screen.getAllByRole('gridcell').every((c) => c.textContent === '')).toBe(true);
  });

  it('shows a caption beside the colour scale when given one', () => {
    render(() => <Heatmap node={node({ legend: 'Elasticity' })} />);
    expect(screen.getByLabelText('Colour scale').textContent).toContain('Elasticity');
  });

  it('labels cells for screen readers', () => {
    render(() => <Heatmap node={node()} />);
    expect(screen.getByLabelText('CP-02 × oil: 2.90')).toBeTruthy();
  });

  it('clicking a cell selects its row and reports the column', () => {
    const sent = captureSent();
    render(() => <Heatmap node={node()} />);
    fireEvent.click(screen.getByLabelText('CP-02 × eur-usd: −1.50'));
    expect(sent.at(-1)).toEqual({
      type: 'event', h: 'r/h#on-select', data: { row: 1, col: 2, index: 1, key: 'CP-02', column: 'eur-usd' },
    });
  });

  it('clicking a row header selects the row', () => {
    const sent = captureSent();
    render(() => <Heatmap node={node()} />);
    fireEvent.click(screen.getByText('CP-01'));
    expect(sent.at(-1)?.data).toMatchObject({ row: 0, key: 'CP-01' });
  });

  it('an explicit height fixes the section and shares it among the rows', () => {
    render(() => <Heatmap node={node({ height: 300 })} />);
    const section = screen.getByTestId('heatmap');
    expect(section.style.height).toBe('300px');
    expect(section.classList.contains('sized')).toBe(true);
    expect(screen.getByRole('grid').style.gridTemplateRows).toBe('auto repeat(2, minmax(0, 1fr))');
  });

  it('keeps its natural height without one', () => {
    render(() => <Heatmap node={node()} />);
    expect(screen.getByTestId('heatmap').style.height).toBe('');
    expect(screen.getByRole('grid').style.gridTemplateRows).toBe('');
  });

  it('highlights the selected row', () => {
    render(() => <Heatmap node={node({ 'selected-row': 'CP-02' })} />);
    expect(screen.getByText('CP-02').classList.contains('selected')).toBe(true);
    expect(document.querySelectorAll('.heatmap-cell.selected')).toHaveLength(3);
  });

  it('shows a tooltip on hover', () => {
    render(() => <Heatmap node={node()} />);
    fireEvent.mouseEnter(screen.getByLabelText('CP-01 × oil: 0.500'));
    expect(screen.getByRole('tooltip').textContent).toContain('CP-01');
    expect(screen.getByRole('tooltip').textContent).toContain('oil');
  });

  it('prints values only when asked', () => {
    render(() => <Heatmap node={node({ 'show-values': true })} />);
    expect(screen.getByLabelText('CP-02 × oil: 2.90').textContent).toBe('2.90');
  });

  it('reports a shape mismatch instead of drawing', () => {
    render(() => <Heatmap node={node({ values: [1, 2, 3] })} />);
    expect(screen.getByRole('alert').textContent).toMatch(/expects 2 × 3/);
    expect(screen.queryAllByRole('gridcell')).toHaveLength(0);
  });

  it('draws a legend with five values: the ends, the middle and the quarter points', () => {
    render(() => <Heatmap node={node()} />);
    const ticks = Array.from(document.querySelectorAll('.heatmap-legend-ticks span')).map((e) => e.textContent);
    expect(ticks).toEqual(['−2.90', '−1.45', '0', '1.45', '2.90']);
  });
});
