// @vitest-environment jsdom
import { cleanup, fireEvent, render, screen, waitFor } from '@solidjs/testing-library';
import { afterEach, describe, expect, it } from 'vitest';
import { FILE_MAX_BYTES, FileButton, Select, Slider, TextInput, Toggle, parseOptions } from './inputs';
import { captureSent, n } from './testing';

afterEach(cleanup);

describe('Slider', () => {
  const node = n('slider', {
    label: 'WWR correlation',
    min: -1,
    max: 1,
    step: 0.05,
    value: 0.25,
    format: 'num',
    'on-change': { $h: 'r/s#on-change' },
  });

  it('renders the label and the formatted value', () => {
    render(() => <Slider node={node} />);
    expect(screen.getByLabelText('WWR correlation')).toBeTruthy();
    expect(screen.getByTestId('slider-value').textContent).toBe('0.250');
  });

  it('commits a snapped numeric value on change', () => {
    const sent = captureSent();
    render(() => <Slider node={node} />);
    const input = screen.getByLabelText('WWR correlation') as HTMLInputElement;
    input.value = '0.62';
    fireEvent.change(input);
    expect(sent.at(-1)).toEqual({ type: 'event', h: 'r/s#on-change', data: { value: 0.6 } });
    expect(screen.getByTestId('slider-value').textContent).toBe('0.600');
  });

  it('sends live updates while dragging (first immediately)', () => {
    const sent = captureSent();
    render(() => <Slider node={node} />);
    const input = screen.getByLabelText('WWR correlation') as HTMLInputElement;
    input.value = '-0.5';
    fireEvent.input(input);
    expect(sent).toHaveLength(1);
    expect(sent[0].data).toEqual({ value: -0.5 });
  });

  it('live: #f sends only on commit', () => {
    const sent = captureSent();
    render(() => <Slider node={{ ...node, p: { ...node.p, live: false } }} />);
    const input = screen.getByLabelText('WWR correlation') as HTMLInputElement;
    input.value = '0.1';
    fireEvent.input(input);
    expect(sent).toHaveLength(0);
    fireEvent.change(input);
    expect(sent).toHaveLength(1);
  });

  it('without a handler nothing is sent', () => {
    const sent = captureSent();
    render(() => <Slider node={n('slider', { label: 'x', min: 0, max: 1, value: 0 })} />);
    const input = screen.getByLabelText('x') as HTMLInputElement;
    input.value = '1';
    fireEvent.change(input);
    expect(sent).toHaveLength(0);
  });
});

describe('Select', () => {
  it('parses string and pair options', () => {
    expect(parseOptions(['a', ['b', 'Bee']])).toEqual([
      { value: 'a', label: 'a' },
      { value: 'b', label: 'Bee' },
    ]);
    expect(parseOptions('nope')).toEqual([]);
  });

  it('sends the chosen value', () => {
    const sent = captureSent();
    render(() => (
      <Select node={n('select', {
        label: 'Shock driver',
        options: [['oil', 'Oil'], ['usd-10y', 'USD 10y']],
        value: 'oil',
        'on-change': { $h: 'r/sel#on-change' },
      })} />
    ));
    const select = screen.getByLabelText('Shock driver') as HTMLSelectElement;
    expect(select.options).toHaveLength(2);
    select.value = 'usd-10y';
    fireEvent.change(select);
    expect(sent.at(-1)).toEqual({ type: 'event', h: 'r/sel#on-change', data: { value: 'usd-10y' } });
  });
});

describe('Toggle', () => {
  it('reflects the value and sends the new state', () => {
    const sent = captureSent();
    render(() => (
      <Toggle node={n('toggle', { label: 'Collateralised', value: true, 'on-change': { $h: 'r/t#on-change' } })} />
    ));
    const box = screen.getByLabelText('Collateralised') as HTMLInputElement;
    expect(box.checked).toBe(true);
    fireEvent.click(box);
    expect(sent.at(-1)).toEqual({ type: 'event', h: 'r/t#on-change', data: { value: false } });
  });
});

describe('FileButton', () => {
  const node = n('file-button', { label: 'Load CSV', accept: '.csv', 'on-load': { $h: 'r/f#on-load' } });
  const pick = (file: File) => {
    const input = document.querySelector('input[type="file"]') as HTMLInputElement;
    Object.defineProperty(input, 'files', { value: [file], configurable: true });
    fireEvent.change(input);
  };

  it('a button opens a hidden picker restricted by accept', () => {
    render(() => <FileButton node={node} />);
    expect(screen.getByRole('button', { name: 'Load CSV' })).toBeTruthy();
    const input = document.querySelector('input[type="file"]') as HTMLInputElement;
    expect(input.hidden).toBe(true);
    expect(input.accept).toBe('.csv');
  });

  it('sends the file name and text', async () => {
    const sent = captureSent();
    render(() => <FileButton node={node} />);
    const text = 'name,hazard\nA,0.01\n';
    pick(new File([text], 'book.csv', { type: 'text/csv' }));
    await waitFor(() => expect(sent).toHaveLength(1));
    expect(sent[0]).toEqual({ type: 'event', h: 'r/f#on-load', data: { name: 'book.csv', text } });
  });

  it('refuses a file over the limit without sending', async () => {
    const sent = captureSent();
    render(() => <FileButton node={node} />);
    pick(new File(['x'.repeat(FILE_MAX_BYTES + 1)], 'huge.csv'));
    await waitFor(() => expect(screen.getByRole('alert').textContent).toContain('huge.csv'));
    expect(sent).toHaveLength(0);
  });
});

describe('TextInput', () => {
  const node = n('text-input', { label: 'Name', value: 'smoking', 'on-change': { $h: 'r/t#on-change' } });

  it('shows the value and sends nothing while typing', () => {
    const sent = captureSent();
    render(() => <TextInput node={node} />);
    const input = screen.getByLabelText('Name') as HTMLInputElement;
    expect(input.value).toBe('smoking');
    input.value = 'smoke';
    fireEvent.input(input);
    expect(sent).toHaveLength(0);
  });

  it('commits on Enter, once', () => {
    const sent = captureSent();
    render(() => <TextInput node={node} />);
    const input = screen.getByLabelText('Name') as HTMLInputElement;
    input.value = 'tobacco';
    fireEvent.input(input);
    fireEvent.keyDown(input, { key: 'Enter' });
    fireEvent.blur(input);
    expect(sent).toEqual([{ type: 'event', h: 'r/t#on-change', data: { value: 'tobacco' } }]);
  });

  it('commits on blur; an unchanged value is not sent', () => {
    const sent = captureSent();
    render(() => <TextInput node={node} />);
    const input = screen.getByLabelText('Name') as HTMLInputElement;
    fireEvent.input(input);
    fireEvent.blur(input);
    expect(sent).toHaveLength(0);
    input.value = 'tar';
    fireEvent.input(input);
    fireEvent.blur(input);
    expect(sent.at(-1)?.data).toEqual({ value: 'tar' });
  });

  it('Escape restores the server value', () => {
    const sent = captureSent();
    render(() => <TextInput node={node} />);
    const input = screen.getByLabelText('Name') as HTMLInputElement;
    input.value = 'oops';
    fireEvent.input(input);
    fireEvent.keyDown(input, { key: 'Escape' });
    expect(input.value).toBe('smoking');
    fireEvent.blur(input);
    expect(sent).toHaveLength(0);
  });

  it('multiline: Enter is a new line, Ctrl+Enter commits', () => {
    const sent = captureSent();
    render(() => <TextInput node={{ ...node, p: { ...node.p, multiline: true } }} />);
    const area = screen.getByLabelText('Name') as HTMLTextAreaElement;
    expect(area.tagName).toBe('TEXTAREA');
    area.value = 'line one';
    fireEvent.input(area);
    fireEvent.keyDown(area, { key: 'Enter' });
    expect(sent).toHaveLength(0);
    fireEvent.keyDown(area, { key: 'Enter', ctrlKey: true });
    expect(sent.at(-1)?.data).toEqual({ value: 'line one' });
  });
});
