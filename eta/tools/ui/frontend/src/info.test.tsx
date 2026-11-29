// @vitest-environment jsdom
import { cleanup, fireEvent, render, screen } from '@solidjs/testing-library';
import { afterEach, describe, expect, it } from 'vitest';
import { InfoButton, InfoDrawer, closeInfo, hasInfo, info, setTab, sourceOf, tab, withoutRepeatedTitle } from './info';

afterEach(() => {
  closeInfo();
  setTab('explain');
  cleanup();
});

describe('withoutRepeatedTitle', () => {
  it('drops a leading heading equal to the title, keeps a different one', () => {
    expect(withoutRepeatedTitle('# Hedges\n\nBody', 'hedges')).toBe('\nBody');
    expect(withoutRepeatedTitle('# How to read it\n\nBody', 'Hedges')).toBe('# How to read it\n\nBody');
  });
});

describe('panel help', () => {
  it('no info, no button', () => {
    render(() => <InfoButton id="r/a" title="A" p={{}} />);
    expect(screen.queryByRole('button')).toBeNull();
  });

  it('the button opens the drawer with rendered markdown; again closes it', () => {
    render(() => (
      <>
        <InfoButton id="r/a" title="Hedges" p={{ info: '## Reading it\n\n- **Buy** futures' }} />
        <InfoDrawer />
      </>
    ));
    const button = screen.getByRole('button', { name: 'About Hedges' });
    fireEvent.click(button);
    expect(info()?.id).toBe('r/a');
    expect(button.getAttribute('aria-expanded')).toBe('true');
    expect(document.querySelector('#info-title')!.textContent).toBe('Hedges');
    expect(document.querySelector('.info-body h3')!.textContent).toBe('Reading it');
    expect(document.querySelector('.info-body strong')!.textContent).toBe('Buy');
    fireEvent.click(button);
    expect(info()).toBeNull();
  });

  it('Escape and the close button dismiss it', () => {
    render(() => (
      <>
        <InfoButton id="r/a" title="A" p={{ info: 'text' }} />
        <InfoDrawer />
      </>
    ));
    fireEvent.click(screen.getByRole('button', { name: 'About A' }));
    fireEvent.keyDown(window, { key: 'Escape' });
    expect(info()).toBeNull();
    fireEvent.click(screen.getByRole('button', { name: 'About A' }));
    fireEvent.click(screen.getByRole('button', { name: 'Close' }));
    expect(info()).toBeNull();
  });

  const snippet = { file: 'app.eta', name: 'loss-plot', code: '(defun loss-plot (s) 1)' };

  it('source alone opens straight on the code, without tabs', () => {
    render(() => (
      <>
        <InfoButton id="r/a" title="Loss" p={{ source: [snippet] }} />
        <InfoDrawer />
      </>
    ));
    fireEvent.click(screen.getByRole('button', { name: 'About Loss' }));
    expect(screen.queryByRole('tab')).toBeNull();
    expect(document.querySelector('.code-name')!.textContent).toBe('loss-plot');
    expect(document.querySelector('.code-file')!.textContent).toBe('app.eta');
    expect(document.querySelector('pre.code .tok-def')!.textContent).toBe('loss-plot');
    expect(document.querySelector('.info-drawer')!.classList.contains('code')).toBe(true);
  });

  it('info and source give Explain and Code tabs; the choice carries to the next panel', () => {
    render(() => (
      <>
        <InfoButton id="r/a" title="Loss" p={{ info: 'Why it **falls**', source: [snippet] }} />
        <InfoButton id="r/b" title="Bars" p={{ info: 'Sizes', source: [{ ...snippet, name: 'bars' }] }} />
        <InfoDrawer />
      </>
    ));
    fireEvent.click(screen.getByRole('button', { name: 'About Loss' }));
    const tabs = screen.getAllByRole('tab');
    expect(tabs.map((t) => t.textContent)).toEqual(['Explain', 'Code']);
    expect(tabs[0].getAttribute('aria-selected')).toBe('true');
    expect(document.querySelector('.info-body strong')!.textContent).toBe('falls');
    expect(document.querySelector('pre.code')).toBeNull();

    fireEvent.click(tabs[1]);
    expect(tab()).toBe('code');
    expect(document.querySelector('.code-name')!.textContent).toBe('loss-plot');

    fireEvent.click(screen.getByRole('button', { name: 'About Bars' }));
    expect(document.querySelector('.code-name')!.textContent).toBe('bars');
  });

  it('falls back to Explain when the chosen Code tab has nothing', () => {
    setTab('code');
    render(() => (
      <>
        <InfoButton id="r/a" title="A" p={{ info: 'Only *words*' }} />
        <InfoDrawer />
      </>
    ));
    fireEvent.click(screen.getByRole('button', { name: 'About A' }));
    expect(document.querySelector('.info-body em')!.textContent).toBe('words');
  });

  it('ignores malformed source entries', () => {
    expect(sourceOf({ source: [snippet, { code: '' }, 'x', null, { name: 'n' }] })).toEqual([snippet]);
    expect(sourceOf({ source: 'nope' })).toEqual([]);
    expect(hasInfo({ source: [] })).toBe(false);
    expect(hasInfo({ source: [snippet] })).toBe(true);
  });
});
