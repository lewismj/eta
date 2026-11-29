// @vitest-environment jsdom
import { cleanup, fireEvent, render, screen } from '@solidjs/testing-library';
import { afterEach, describe, expect, it } from 'vitest';
import { InfoButton, InfoDrawer, closeInfo, info, withoutRepeatedTitle } from './info';

afterEach(() => {
  closeInfo();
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
    render(() => <InfoButton id="r/a" title="A" info={undefined} />);
    expect(screen.queryByRole('button')).toBeNull();
  });

  it('the button opens the drawer with rendered markdown; again closes it', () => {
    render(() => (
      <>
        <InfoButton id="r/a" title="Hedges" info={'## Reading it\n\n- **Buy** futures'} />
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
        <InfoButton id="r/a" title="A" info="text" />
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
});
