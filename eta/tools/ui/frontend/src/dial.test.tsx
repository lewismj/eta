// @vitest-environment jsdom
import { cleanup, fireEvent, render, screen } from '@solidjs/testing-library';
import { afterEach, beforeEach, describe, expect, it, vi } from 'vitest';
import { DIAL_KEY_PAUSE_MS, Dial } from './dial';
import { captureSent, n } from './testing';

beforeEach(() => vi.useFakeTimers());
afterEach(() => {
  cleanup();
  vi.useRealTimers();
});

const node = (extra: Record<string, unknown> = {}) =>
  n('dial', {
    label: 'Rounds',
    min: 0,
    max: 100,
    step: 10,
    value: 50,
    hint: 'How many to play',
    'on-change': { $h: 'r/d#on-change' },
    ...extra,
  });

const box = () => screen.getByLabelText('Rounds', { selector: 'input' }) as HTMLInputElement;
const knob = () => screen.getByTestId('dial-knob');

describe('Dial', () => {
  it('shows the label, the value in the box, the hint, and lights ticks up to the value', () => {
    const { container } = render(() => <Dial node={node()} />);
    expect(box().value).toBe('50');
    expect(screen.getByText('How many to play')).toBeTruthy();
    expect(knob().getAttribute('aria-valuenow')).toBe('50');
    expect(container.querySelectorAll('.dial-tick.on')).toHaveLength(6);
  });

  it('lit ticks carry their place on the arc, for the accent-to-pink shading', () => {
    const { container } = render(() => <Dial node={node()} />);
    const ticks = container.querySelectorAll<SVGLineElement>('.dial-tick');
    expect(ticks[0].style.getPropertyValue('--mix')).toBe('0%');
    expect(ticks[10].style.getPropertyValue('--mix')).toBe('100%');
  });

  it('arrow keys move by a step and send once they pause', () => {
    const sent = captureSent();
    render(() => <Dial node={node()} />);
    fireEvent.keyDown(knob(), { key: 'ArrowUp' });
    fireEvent.keyDown(knob(), { key: 'ArrowUp' });
    expect(box().value).toBe('70');
    expect(sent).toHaveLength(0);
    vi.advanceTimersByTime(DIAL_KEY_PAUSE_MS);
    expect(sent).toEqual([{ type: 'event', h: 'r/d#on-change', data: { value: 70 } }]);
  });

  it("with 'live, values are sent on the way too", () => {
    const sent = captureSent();
    render(() => <Dial node={node({ live: true })} />);
    fireEvent.keyDown(knob(), { key: 'ArrowUp' });
    expect(sent.map((m) => m.data)).toEqual([{ value: 60 }]);
    vi.advanceTimersByTime(DIAL_KEY_PAUSE_MS);
    // The pause sends nothing more: 60 has gone already.
    expect(sent).toHaveLength(1);
  });

  it('stays in range', () => {
    const sent = captureSent();
    render(() => <Dial node={node({ value: 100 })} />);
    fireEvent.keyDown(knob(), { key: 'ArrowUp' });
    vi.advanceTimersByTime(DIAL_KEY_PAUSE_MS);
    expect(box().value).toBe('100');
    expect(sent).toHaveLength(0);
  });

  it('a typed number is sent on Enter', () => {
    const sent = captureSent();
    render(() => <Dial node={node()} />);
    fireEvent.input(box(), { target: { value: '42' } });
    fireEvent.keyDown(box(), { key: 'Enter' });
    expect(sent.map((m) => m.data)).toEqual([{ value: 42 }]);
  });

  it('a wrong number is not sent, and the box says what is allowed', () => {
    const sent = captureSent();
    render(() => <Dial node={node({ whole: true })} />);
    fireEvent.input(box(), { target: { value: '4.5' } });
    fireEvent.keyDown(box(), { key: 'Enter' });
    expect(sent).toHaveLength(0);
    expect(box().getAttribute('aria-invalid')).toBe('true');
    expect(screen.getByText('Enter 0 to 100, a whole number.')).toBeTruthy();
  });

  it('without a handler nothing is sent', () => {
    const sent = captureSent();
    render(() => <Dial node={node({ 'on-change': undefined })} />);
    fireEvent.keyDown(knob(), { key: 'End' });
    vi.advanceTimersByTime(DIAL_KEY_PAUSE_MS);
    expect(box().value).toBe('100');
    expect(sent).toHaveLength(0);
  });
});
