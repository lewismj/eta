// @vitest-environment jsdom
import { beforeEach, describe, expect, it } from 'vitest';
import { applyTheme, hostControlsTheme, initialTheme, theme, toggleTheme } from './theme';

describe('initialTheme precedence', () => {
  it('defaults to dark', () => {
    expect(initialTheme('', null)).toBe('dark');
    expect(initialTheme('?t=abc', null, undefined)).toBe('dark');
  });
  it("uses the app's 'theme when nothing else chooses", () => {
    expect(initialTheme('', null, 'light')).toBe('light');
  });
  it('a stored viewer choice beats the app', () => {
    expect(initialTheme('', 'dark', 'light')).toBe('dark');
  });
  it('the host (VS Code) beats everything', () => {
    expect(initialTheme('?t=x&theme=light', 'dark', 'dark')).toBe('light');
  });
  it('ignores invalid values', () => {
    expect(initialTheme('?theme=neon', 'sepia', 'plaid')).toBe('dark');
  });
  it('detects host control', () => {
    expect(hostControlsTheme('?theme=dark')).toBe(true);
    expect(hostControlsTheme('?t=1')).toBe(false);
  });
});

describe('applyTheme and toggleTheme', () => {
  beforeEach(() => {
    localStorage.clear();
    applyTheme('dark');
  });
  it('sets the document attribute and the signal', () => {
    applyTheme('light');
    expect(document.documentElement.dataset.theme).toBe('light');
    expect(theme()).toBe('light');
  });
  it('toggle flips and remembers the choice', () => {
    toggleTheme();
    expect(theme()).toBe('light');
    expect(localStorage.getItem('eta-ui-theme')).toBe('light');
    toggleTheme();
    expect(theme()).toBe('dark');
    expect(localStorage.getItem('eta-ui-theme')).toBe('dark');
  });
  it('a plain apply does not persist', () => {
    applyTheme('light');
    expect(localStorage.getItem('eta-ui-theme')).toBeNull();
  });
});
