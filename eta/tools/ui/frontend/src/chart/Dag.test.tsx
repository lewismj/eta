// @vitest-environment jsdom
import { cleanup, fireEvent, render, screen } from '@solidjs/testing-library';
import { afterEach, beforeAll, describe, expect, it } from 'vitest';
import { captureSent, n } from '../testing';
import { Dag } from './Dag';

afterEach(cleanup);

// jsdom has no layout: report a fixed size so the graph is laid out.
beforeAll(() => {
  // jsdom has no PointerEvent, and without it testing-library sends a plain
  // Event with no coordinates; a MouseEvent carries clientX/clientY.
  if (typeof globalThis.PointerEvent === 'undefined') {
    globalThis.PointerEvent = class extends MouseEvent {} as unknown as typeof PointerEvent;
  }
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

  it('marks nodes, shows badges and tones edges', () => {
    const { container } = render(() => (
      <Dag
        node={node({
          nodes: [
            { id: 'oil', label: 'Oil', group: 'driver', badge: 'X' },
            { id: 'hazard', label: 'Hazard', mark: 'conditioned', badge: 'Z' },
            { id: 'cva', label: 'CVA', group: 'outcome' },
          ],
          edges: [
            { from: 'oil', to: 'hazard', tone: 'blocked' },
            { from: 'hazard', to: 'cva', tone: 'open' },
            { from: 'oil', to: 'cva', kind: 'bidirected' },
          ],
        })}
      />
    ));
    const hazard = container.querySelector('[data-node="hazard"]')!;
    expect(hazard.classList.contains('mark-conditioned')).toBe(true);
    expect(hazard.getAttribute('aria-label')).toContain('(conditioned)');
    expect(hazard.querySelector('.dag-badge')!.textContent).toBe('Z');
    expect(container.querySelector('[data-edge="oil->hazard"]')!.classList.contains('tone-blocked')).toBe(true);
    // An open path flows even without a weight; a mixed graph gets arrowheads,
    // and a bidirected edge one at each end.
    expect(container.querySelector('[data-edge="hazard->cva"] .dag-edge-flow')).not.toBeNull();
    expect(container.querySelectorAll('[data-edge="hazard->cva"] .dag-arrow')).toHaveLength(1);
    expect(container.querySelectorAll('[data-edge="oil<->cva"] .dag-arrow')).toHaveLength(2);
  });

  it('sends a clicked edge to on-edge', () => {
    const sent = captureSent();
    const { container } = render(() => <Dag node={node({ 'on-edge': { $h: 'r/dag#on-edge' } })} />);
    fireEvent.click(container.querySelector('[data-edge="oil->hazard"] .dag-edge-hit')!);
    expect(sent).toEqual([{ type: 'event', h: 'r/dag#on-edge', data: { from: 'oil', to: 'hazard', kind: 'directed' } }]);
    expect(container.querySelector('[data-edge="hazard->cva"]')!.classList.contains('clickable')).toBe(true);
  });

  it('has no edge hit areas without on-edge', () => {
    const { container } = render(() => <Dag node={node()} />);
    expect(container.querySelector('.dag-edge-hit')).toBeNull();
  });

  it('dragging from one node onto another sends on-connect, not a click', () => {
    const sent = captureSent();
    const { container } = render(() => <Dag node={node({ 'on-connect': { $h: 'r/dag#on-connect' } })} />);
    const pos = (id: string) => {
      const t = container.querySelector(`[data-node="${id}"]`)!.getAttribute('transform')!;
      const [x, y] = t.match(/-?[\d.]+/g)!.map(Number);
      return { clientX: x, clientY: y };
    };
    const oil = container.querySelector('[data-node="oil"]')!;
    fireEvent.pointerDown(oil, { ...pos('oil'), button: 0 });
    fireEvent.pointerMove(window, pos('cva'));
    expect(container.querySelector('.dag-rubber')).not.toBeNull();
    expect(container.querySelector('[data-node="cva"]')!.classList.contains('drop-target')).toBe(true);
    fireEvent.pointerUp(window, pos('cva'));
    fireEvent.click(oil);
    expect(sent).toEqual([{ type: 'event', h: 'r/dag#on-connect', data: { from: 'oil', to: 'cva' } }]);
    expect(container.querySelector('.dag-rubber')).toBeNull();
  });

  it('a press without a drag is still a click', () => {
    const sent = captureSent();
    const { container } = render(() => <Dag node={node({ 'on-connect': { $h: 'r/dag#on-connect' } })} />);
    const oil = container.querySelector('[data-node="oil"]')!;
    fireEvent.pointerDown(oil, { clientX: 0, clientY: 0, button: 0 });
    fireEvent.pointerUp(window, { clientX: 0, clientY: 0 });
    fireEvent.click(oil);
    expect(sent).toEqual([{ type: 'event', h: 'r/dag#on-select', data: { id: 'oil' } }]);
  });
});

