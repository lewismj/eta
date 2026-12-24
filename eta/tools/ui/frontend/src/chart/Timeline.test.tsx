// @vitest-environment jsdom
import { cleanup, fireEvent, render, screen } from '@solidjs/testing-library';
import { afterEach, describe, expect, it } from 'vitest';
import { captureSent, n } from '../testing';
import { Timeline } from './Timeline';

afterEach(cleanup);

const node = (extra: Record<string, unknown> = {}) =>
  n('timeline', {
    title: 'Actors',
    lanes: [{ id: 'p1', label: 'server' }, { id: 'p2', label: 'worker' }],
    spans: [{ lane: 'p1', start: 0, end: 300 }, { lane: 'p2', start: 400, end: 800, tone: 'error' }],
    marks: [{ lane: 'p2', at: 800, kind: 'error', label: 'crash' }, { lane: 'p1', at: 50, kind: 'start' }],
    arrows: [{ from: 'p1', to: 'p2', at: 350, label: '24 bytes' }],
    'on-select': { $h: 'r/t#on-select' },
    ...extra,
  });

describe('Timeline', () => {
  it('draws a lane per actor and every span, mark and arrow', () => {
    render(() => <Timeline node={node()} />);
    expect(screen.getAllByRole('button').map((e) => e.textContent)).toEqual(['server', 'worker']);
    expect(document.querySelectorAll('.tl-span')).toHaveLength(2);
    expect(document.querySelectorAll('.tl-span.tone-error')).toHaveLength(1);
    expect(document.querySelectorAll('.tl-mark')).toHaveLength(2);
    expect(document.querySelectorAll('.tl-mark.kind-error')).toHaveLength(1);
    expect(document.querySelectorAll('.tl-arrow')).toHaveLength(1);
  });

  it('shows only the last window', () => {
    render(() => <Timeline node={node({ window: 200 })} />);
    expect(document.querySelectorAll('.tl-span')).toHaveLength(1);
    expect(document.querySelectorAll('.tl-arrow')).toHaveLength(0);
  });

  it('says what is wrong instead of drawing a bad timeline', () => {
    render(() => <Timeline node={node({ arrows: [{ from: 'p1', to: 'nobody', at: 1 }] })} />);
    expect(screen.getByRole('alert').textContent).toMatch(/unknown lane/);
  });

  it('sends the lane chosen', () => {
    const sent = captureSent();
    render(() => <Timeline node={node()} />);
    fireEvent.click(screen.getByLabelText('worker'));
    expect(sent.at(-1)).toEqual({ type: 'event', h: 'r/t#on-select', data: { id: 'p2', index: 1 } });
  });
});
