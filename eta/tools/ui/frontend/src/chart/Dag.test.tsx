// @vitest-environment jsdom
import { cleanup, fireEvent, render, screen } from '@solidjs/testing-library';
import { afterEach, beforeAll, describe, expect, it } from 'vitest';
import { captureSent, n } from '../testing';
import { Dag } from './Dag';

afterEach(cleanup);

// jsdom has no layout: report a fixed size so the graph is laid out.
beforeAll(() => {
  globalThis.ResizeObserver = class {
    constructor(private cb: ResizeObserverCallback) {}
    observe() {
      this.cb([{ contentRect: { width: 800, height: 300 } } as ResizeObserverEntry], this as unknown as ResizeObserver);
    }
    unobserve() {}
    disconnect() {}
  } as unknown as typeof ResizeObserver;
});

const node = (extra: Record<string, unknown> = {}) =>
  n('dag', {
    title: 'Causal mechanism',
    nodes: [
      { id: 'oil', label: 'Oil', value: 0.1, format: 'pct', group: 'driver' },
      { id: 'hazard', label: 'Hazard', value: 0.025, format: 'pct', note: 'λ = λ₀ exp(β·shock)' },
      { id: 'cva', label: 'CVA', value: 4200, format: 'usd', group: 'outcome' },
    ],
    edges: [
      { from: 'oil', to: 'hazard', weight: 2.91, label: 'β' },
      { from: 'hazard', to: 'cva' },
    ],
    selectable: ['oil'],
    'on-select': { $h: 'r/dag#on-select' },
    ...extra,
  });

describe('Dag', () => {
  it('renders nodes with formatted values and edges with labels', () => {
    const { container } = render(() => <Dag node={node()} />);
    expect(container.querySelectorAll('[data-node]')).toHaveLength(3);
    expect(container.querySelectorAll('[data-edge]')).toHaveLength(2);
    expect(container.querySelector('[data-node="oil"] .dag-value')!.textContent).toBe('10.00%');
    expect(container.querySelector('[data-node="cva"] .dag-value')!.textContent).toBe('$4,200');
    expect(container.querySelector('[data-edge="oil->hazard"] .dag-edge-label')!.textContent).toBe('β 2.91');
    expect(container.querySelector('[data-edge="oil->hazard"]')!.classList.contains('pos')).toBe(true);
    expect(container.querySelector('[data-edge="hazard->cva"] .dag-edge-flow')).toBeNull();
  });

  it('only selectable nodes are buttons, and clicking one sends its id', () => {
    const sent = captureSent();
    render(() => <Dag node={node()} />);
    const buttons = screen.getAllByRole('button');
    expect(buttons).toHaveLength(1);
    fireEvent.click(buttons[0]);
    fireEvent.keyDown(buttons[0], { key: 'Enter' });
    expect(sent).toEqual([
      { type: 'event', h: 'r/dag#on-select', data: { id: 'oil' } },
      { type: 'event', h: 'r/dag#on-select', data: { id: 'oil' } },
    ]);
  });

  it('marks the selected node and focuses paths on hover', () => {
    const { container } = render(() => <Dag node={node({ selected: 'oil' })} />);
    expect(container.querySelector('[data-node="oil"]')!.classList.contains('selected')).toBe(true);
    fireEvent.pointerEnter(container.querySelector('[data-node="hazard"]')!);
    expect(container.querySelector('svg')!.classList.contains('focusing')).toBe(true);
    expect(screen.getByRole('tooltip').textContent).toContain('λ = λ₀ exp(β·shock)');
    expect(screen.getByRole('tooltip').textContent).toContain('← Oil');
  });

  it('shows the problem instead of a broken graph', () => {
    render(() => <Dag node={node({ edges: [{ from: 'oil', to: 'nowhere' }] })} />);
    expect(screen.getByRole('alert').textContent).toMatch(/unknown node/);
  });
});
