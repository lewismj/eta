// @vitest-environment jsdom
import { beforeEach, describe, expect, it } from 'vitest';
import { applyTheme, chooseLook, hostControls, initTheme, initialTheme, parseTheme, theme, toggleMode } from './theme';

describe('initialTheme precedence', () => {
  it('defaults to Sumi, dark', () => {
    expect(initialTheme('', {})).toBe('sumi-dark');
    expect(initialTheme('?t=abc', {}, undefined)).toBe('sumi-dark');
  });
  it("uses the app's 'theme when nothing else chooses", () => {
    expect(initialTheme('', {}, 'light')).toBe('sumi-light');
    expect(initialTheme('', {}, 'classic')).toBe('classic-dark');
    expect(initialTheme('', {}, 'classic-light')).toBe('classic-light');
  });
  it('a stored viewer choice beats the app, for the half it gives', () => {
    expect(initialTheme('', { mode: 'dark' }, 'classic-light')).toBe('classic-dark');
    expect(initialTheme('', { look: 'sumi' }, 'classic-light')).toBe('sumi-light');
  });
  it('the host (VS Code) beats everything, for the half it gives', () => {
    expect(initialTheme('?t=x&theme=light', { look: 'classic', mode: 'dark' }, 'dark')).toBe('classic-light');
    expect(initialTheme('?theme=classic-dark', { look: 'sumi', mode: 'light' })).toBe('classic-dark');
  });
  it('ignores invalid values', () => {
    expect(initialTheme('?theme=neon', {}, 'plaid')).toBe('sumi-dark');
    expect(parseTheme('classic-neon')).toEqual({});
    expect(parseTheme(7)).toEqual({});
  });
  it('detects what the host controls', () => {
    expect(hostControls('?theme=dark')).toEqual({ look: false, mode: true });
    expect(hostControls('?theme=classic-dark')).toEqual({ look: true, mode: true });
    expect(hostControls('?t=1')).toEqual({ look: false, mode: false });
  });
});

describe('applying and choosing', () => {
  const shown = () => [document.documentElement.dataset.look, document.documentElement.dataset.theme, theme()];
  beforeEach(() => {
    localStorage.clear();
    applyTheme('sumi-dark');
  });
  it('sets the document attributes and the signal, and does not persist', () => {
    applyTheme('classic-light');
    expect(shown()).toEqual(['classic', 'light', 'classic-light']);
    expect(localStorage.length).toBe(0);
  });
  it('each choice leaves the other half alone and is remembered', () => {
    toggleMode();
    expect(theme()).toBe('sumi-light');
    chooseLook('classic');
    expect(shown()).toEqual(['classic', 'light', 'classic-light']);
    applyTheme('sumi-dark');
    initTheme('sumi-dark');
    expect(theme()).toBe('classic-light');
    toggleMode();
    expect(theme()).toBe('classic-dark');
    expect(localStorage.getItem('eta-ui-theme')).toBe('dark');
  });
});
