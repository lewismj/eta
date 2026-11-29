/**
 * Theme selection. Chrome colours follow the Eta VS Code themes (Eta Dark by
 * default, Eta Light); chart data colours stay on the validated palette.
 *
 * Precedence: the host (VS Code passes ?theme=) > the viewer's own toggle
 * (remembered per browser) > the app's 'theme window property > dark.
 */

import { createSignal } from 'solid-js';
import type { Theme } from './chart/color';

export type { Theme };

const STORAGE_KEY = 'eta-ui-theme';

const asTheme = (v: unknown): Theme | null => (v === 'dark' || v === 'light' ? v : null);

/** Pure: decide the initial theme. */
export function initialTheme(search: string, stored: string | null, appTheme?: unknown): Theme {
  const fromHost = asTheme(new URLSearchParams(search).get('theme'));
  return fromHost ?? asTheme(stored) ?? asTheme(appTheme) ?? 'dark';
}

/** True when the host (e.g. VS Code) fixes the theme via the URL. */
export function hostControlsTheme(search: string): boolean {
  return asTheme(new URLSearchParams(search).get('theme')) !== null;
}

const [theme, setThemeSignal] = createSignal<Theme>('dark');
export { theme };

function readStored(): string | null {
  try {
    return typeof localStorage === 'undefined' ? null : localStorage.getItem(STORAGE_KEY);
  } catch {
    return null;
  }
}

/** Apply a theme: the document attribute first (so CSS variables update), then the signal. */
export function applyTheme(t: Theme, remember = false): void {
  if (typeof document !== 'undefined') document.documentElement.dataset.theme = t;
  setThemeSignal(t);
  if (remember) {
    try {
      localStorage.setItem(STORAGE_KEY, t);
    } catch {
      // storage unavailable (private window, blocked); the choice lasts this session
    }
  }
}

/** Initialise from the URL and storage; `appTheme` is the window's 'theme prop. */
export function initTheme(appTheme?: unknown): void {
  const search = typeof location === 'undefined' ? '' : location.search;
  applyTheme(initialTheme(search, readStored(), appTheme));
}

export function toggleTheme(): void {
  applyTheme(theme() === 'dark' ? 'light' : 'dark', true);
}
