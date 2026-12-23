/**
 * Theme selection: a look (Sumi, the default, or Classic) and a mode (dark, the
 * default, or light). Both colour the page (theme.css, sumi.css) and the data
 * in charts (chart/color.ts).
 *
 * A theme is written as a look, a mode or both: "classic", "light",
 * "classic-light". For each half: the host (VS Code passes ?theme=) > the
 * viewer's own choice (remembered per browser) > the app's 'theme window
 * property > the default.
 */

import { batch, createSignal } from 'solid-js';
import type { Look, Mode, Theme } from './chart/color';

export type { Look, Mode, Theme };

/** What the menu offers, in its order. */
export const LOOKS: { value: Look; label: string }[] = [
  { value: 'sumi', label: 'Sumi' },
  { value: 'classic', label: 'Classic' },
];

const MODE_KEY = 'eta-ui-theme';
const LOOK_KEY = 'eta-ui-look';

interface Choice {
  look?: Look;
  mode?: Mode;
}

/** Pure: the halves a theme's name gives. A name with anything else in it gives none. */
export function parseTheme(v: unknown): Choice {
  const out: Choice = {};
  if (typeof v !== 'string') return out;
  for (const part of v.split('-')) {
    if (part === 'dark' || part === 'light') out.mode = part;
    else if (part === 'sumi' || part === 'classic') out.look = part;
    else return {};
  }
  return out;
}

const hostChoice = (search: string): Choice => parseTheme(new URLSearchParams(search).get('theme'));

/** Pure: decide the initial theme. */
export function initialTheme(search: string, stored: Choice, appTheme?: unknown): Theme {
  const c = { look: 'sumi', mode: 'dark', ...parseTheme(appTheme), ...stored, ...hostChoice(search) } as Required<Choice>;
  return `${c.look}-${c.mode}`;
}

/** Which halves the host (e.g. VS Code) fixes via the URL. */
export function hostControls(search: string): { look: boolean; mode: boolean } {
  const c = hostChoice(search);
  return { look: !!c.look, mode: !!c.mode };
}

const [look, setLookSignal] = createSignal<Look>('sumi');
const [mode, setModeSignal] = createSignal<Mode>('dark');
export { look, mode };
export const theme = (): Theme => `${look()}-${mode()}`;

function readStored(): Choice {
  try {
    if (typeof localStorage === 'undefined') return {};
    const { mode } = parseTheme(localStorage.getItem(MODE_KEY));
    const { look } = parseTheme(localStorage.getItem(LOOK_KEY));
    return { ...(look && { look }), ...(mode && { mode }) };
  } catch {
    return {};
  }
}

function remember(key: string, value: string): void {
  try {
    localStorage.setItem(key, value);
  } catch {
    // storage unavailable (private window, blocked); the choice lasts this session
  }
}

/** Apply a theme: the document attributes first (so CSS variables update), then the signals. */
export function applyTheme(t: Theme): void {
  const c = parseTheme(t) as Required<Choice>;
  if (typeof document !== 'undefined') {
    document.documentElement.dataset.look = c.look;
    document.documentElement.dataset.theme = c.mode;
  }
  batch(() => {
    setLookSignal(c.look);
    setModeSignal(c.mode);
  });
}

/** Initialise from the URL and storage; `appTheme` is the window's 'theme prop. */
export function initTheme(appTheme?: unknown): void {
  const search = typeof location === 'undefined' ? '' : location.search;
  applyTheme(initialTheme(search, readStored(), appTheme));
}

/** The viewer's own choices, remembered. */
export function toggleMode(): void {
  const next = mode() === 'dark' ? 'light' : 'dark';
  applyTheme(`${look()}-${next}`);
  remember(MODE_KEY, next);
}
export function chooseLook(next: Look): void {
  applyTheme(`${next}-${mode()}`);
  remember(LOOK_KEY, next);
}
