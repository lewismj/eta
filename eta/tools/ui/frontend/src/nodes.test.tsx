// @vitest-environment jsdom
import { cleanup, fireEvent, render, screen } from '@solidjs/testing-library';
import { afterEach, describe, expect, it } from 'vitest';
import { Children, NodeView, parseTabs } from './nodes';
import { captureSent, n } from './testing';

afterEach(cleanup);

describe('element registry', () => {
  it('renders layout containers with their children', () => {
    render(() => (
      <NodeView node={n('row', {}, [n('panel', { title: 'Assumptions', width: 280 }, [n('text', { text: 'hello' })], 'r/0')])} />
    ));
    expect(screen.getByText('Assumptions')).toBeTruthy();
    expect(screen.getByText('hello')).toBeTruthy();
    const panel = screen.getByText('Assumptions').closest('section')!;
    expect(panel.style.width).toBe('280px');
    expect(['none', '0 0 auto']).toContain(panel.style.flex);
  });

  it("'flex 0 sizes to content", () => {
    render(() => <NodeView node={n('row', { flex: 0 })} />);
    expect(['none', '0 0 auto']).toContain((document.querySelector('.row') as HTMLElement).style.flex);
  });

  it("'align sets the cross-axis alignment", () => {
    render(() => <NodeView node={n('row', { align: 'end' })} />);
    expect((document.querySelector('.row') as HTMLElement).style.alignItems).toBe('flex-end');
  });

  it("text with 'tone critical is an alert", () => {
    render(() => <NodeView node={n('text', { text: 'bad file', tone: 'critical' })} />);
    expect(screen.getByRole('alert').textContent).toBe('bad file');
    expect(screen.getByRole('alert').classList.contains('critical')).toBe(true);
  });

  it('stat formats numbers', () => {
    render(() => <NodeView node={n('stat', { label: 'CVA', value: 118302.4, format: 'int' })} />);
    expect(screen.getByText('118,302')).toBeTruthy();
  });

  it('kv lists label/value pairs', () => {
    render(() => <NodeView node={n('kv', { rows: [['Equities', 0.4], ['Credit', 0.6]], format: 'pct' })} />);
    expect(screen.getByText('Equities')).toBeTruthy();
    expect(screen.getByText('60.00%')).toBeTruthy();
  });

  it('button sends its click handler', () => {
    const sent = captureSent();
    render(() => <NodeView node={n('button', { label: 'Stress', 'on-click': { $h: 'r/b#on-click' } })} />);
    fireEvent.click(screen.getByText('Stress'));
    expect(sent.at(-1)).toEqual({ type: 'event', h: 'r/b#on-click', data: {} });
  });

  it('a disabled button is inert', () => {
    const sent = captureSent();
    render(() => (
      <NodeView node={n('button', { label: 'Undo', disabled: true, 'on-click': { $h: 'r/b#on-click' } })} />
    ));
    const b = screen.getByText('Undo') as HTMLButtonElement;
    expect(b.disabled).toBe(true);
    fireEvent.click(b);
    expect(sent).toHaveLength(0);
  });

  it('unknown element types render a visible placeholder', () => {
    render(() => <NodeView node={n('hologram')} />);
    expect(screen.getByText(/Unknown element: hologram/)).toBeTruthy();
  });

  it('Children renders every child in order', () => {
    render(() => (
      <Children node={n('column', {}, [n('text', { text: 'a' }, [], 'r/0'), n('text', { text: 'b' }, [], 'r/1')])} />
    ));
    expect(Array.from(document.querySelectorAll('.text')).map((e) => e.textContent)).toEqual(['a', 'b']);
  });
});

describe('icons', () => {
  it("a card's 'icon is drawn before its title, hidden from screen readers", () => {
    render(() => <NodeView node={n('card', { title: 'Data', icon: 'database', 'on-click': { $h: 'r/c#on-click' } }, [], 'r/c')} />);
    const card = screen.getByRole('button', { name: 'Data' });
    const icon = card.querySelector('.ui-icon')!;
    expect(icon.getAttribute('data-icon')).toBe('database');
    expect(icon.getAttribute('aria-hidden')).toBe('true');
    expect(icon.querySelector('svg')).toBeTruthy();
    expect(icon.nextElementSibling?.textContent).toBe('Data');
  });

  it('panels take an icon too', () => {
    render(() => <NodeView node={n('panel', { title: 'Compute', icon: 'cpu' }, [], 'r/p')} />);
    expect(document.querySelector('[data-icon="cpu"] svg')).toBeTruthy();
  });

  it('an unknown icon name draws nothing, and the title still shows', () => {
    render(() => <NodeView node={n('card', { title: 'Odd', icon: 'no-such-icon' }, [], 'r/o')} />);
    expect(document.querySelector('.ui-icon')).toBeNull();
    expect(screen.getByText('Odd')).toBeTruthy();
  });
});

describe('tabs', () => {
  const tabs = (value: string) =>
    n(
      'tabs',
      { tabs: [['wwr', 'Wrong-way risk'], ['scen', 'Scenario analysis']], value, 'on-change': { $h: 'r/t#on-change' } },
      [n('text', { text: `content of ${value}` }, [], 'r/t/0')],
      'r/t',
    );

  it('renders a tab bar with the active tab selected, and its content', () => {
    render(() => <NodeView node={tabs('wwr')} />);
    const all = screen.getAllByRole('tab');
    expect(all.map((t) => t.textContent)).toEqual(['Wrong-way risk', 'Scenario analysis']);
    expect(all[0].getAttribute('aria-selected')).toBe('true');
    expect(all[1].getAttribute('tabindex')).toBe('-1');
    expect(screen.getByRole('tabpanel').textContent).toBe('content of wwr');
  });

  it('choosing another tab sends its id; the active one sends nothing', () => {
    const sent = captureSent();
    render(() => <NodeView node={tabs('wwr')} />);
    fireEvent.click(screen.getByRole('tab', { name: 'Wrong-way risk' }));
    expect(sent).toHaveLength(0);
    fireEvent.click(screen.getByRole('tab', { name: 'Scenario analysis' }));
    expect(sent.at(-1)).toEqual({ type: 'event', h: 'r/t#on-change', data: { value: 'scen' } });
  });

  it('arrow keys move to the next tab', () => {
    const sent = captureSent();
    render(() => <NodeView node={tabs('wwr')} />);
    fireEvent.keyDown(screen.getByRole('tab', { name: 'Wrong-way risk' }), { key: 'ArrowRight' });
    expect(sent.at(-1)?.data).toEqual({ value: 'scen' });
  });

  it('parses [id, label] pairs and bare ids', () => {
    expect(parseTabs([['a', 'A'], 'b'])).toEqual([{ id: 'a', label: 'A' }, { id: 'b', label: 'b' }]);
    expect(parseTabs(undefined)).toEqual([]);
  });
});

describe('markdown', () => {
  it('renders markdown in the page and tints it by tone', () => {
    render(() => <NodeView node={n('markdown', { text: 'The estimate is **biased**.', tone: 'critical' })} />);
    const el = document.querySelector('.inline-markdown') as HTMLElement;
    expect(el.querySelector('strong')!.textContent).toBe('biased');
    expect(el.classList.contains('tone-critical')).toBe(true);
  });
});

describe('float', () => {
  it('pins its children to a corner, bottom-right by default', () => {
    render(() => <NodeView node={n('float', { title: 'Working' }, [n('progress', { label: 'a', value: 0.5 }, [], 'f/a')])} />);
    const box = document.querySelector('.float')!;
    expect(box.classList.contains('float-bottom-right')).toBe(true);
    expect(screen.getByText('Working')).toBeTruthy();
    expect(screen.getByRole('progressbar')).toBeTruthy();
  });
  it('takes another corner', () => {
    render(() => <NodeView node={n('float', { corner: 'top-left' })} />);
    expect(document.querySelector('.float')!.classList.contains('float-top-left')).toBe(true);
  });
});

describe('progress', () => {
  it('shows a determinate bar with its detail', () => {
    render(() => <NodeView node={n('progress', { label: 'Backtest', value: 0.25, detail: '60 / 240 months' })} />);
    const bar = screen.getByRole('progressbar');
    expect(bar.getAttribute('aria-valuenow')).toBe('25');
    expect((bar.firstElementChild as HTMLElement).style.width).toBe('25%');
    expect(screen.getByText('60 / 240 months')).toBeTruthy();
  });

  it('is indeterminate without a value and complete at 1', () => {
    render(() => (
      <NodeView node={n('row', {}, [n('progress', { label: 'a' }, [], 'r/a'), n('progress', { label: 'b', value: 1 }, [], 'r/b')])} />
    ));
    const [a, b] = Array.from(document.querySelectorAll('.progress'));
    expect(a.classList.contains('indeterminate')).toBe(true);
    expect(screen.getAllByRole('progressbar')[0].getAttribute('aria-valuenow')).toBeNull();
    expect(b.classList.contains('complete')).toBe(true);
  });
});
