import '@fontsource-variable/inter';
import './theme.css';
import './sumi.css';

import { For, Show, createEffect } from 'solid-js';
import { createStore, reconcile } from 'solid-js/store';
import { render } from 'solid-js/web';
import { Connection, Message, Status } from './protocol';
import { sessionKey } from './session';
import { downloadText } from './download';
import type { UiNode } from './model';
import { setSender, str } from './model';
import { Children } from './nodes';
import { InfoDrawer, drawerOnCode, info } from './info';
import { LOOKS, chooseLook, hostControls, initTheme, look, mode, toggleMode, type Look } from './theme';

interface Toast {
  id: number;
  title: string;
  message: string;
}

interface AppState {
  tree: UiNode | null;
  rev: number;
  status: Status;
  /** Why the app has stopped for this page, or that it is full. */
  notice: { kind: 'ended' | 'busy'; message: string } | null;
  toasts: Toast[];
}

const [state, setState] = createStore<AppState>({
  tree: null,
  rev: 0,
  status: 'connecting',
  notice: null,
  toasts: [],
});

let toastSeq = 0;
function pushToast(title: string, message: string): void {
  const id = ++toastSeq;
  setState('toasts', (ts) => [...ts, { id, title, message }].slice(-4));
  setTimeout(() => setState('toasts', (ts) => ts.filter((t) => t.id !== id)), 9000);
}

initTheme();
let appThemeApplied = false;

let connection: Connection | null = null;

function onMessage(msg: Message): void {
  switch (msg.type) {
    case 'render': {
      if (state.notice) setState('notice', null);
      const tree = msg.tree as UiNode;
      // The app's own 'theme applies once, unless the host or viewer chose.
      if (!appThemeApplied) {
        appThemeApplied = true;
        initTheme(tree.p.theme);
      }
      // Keyed by node id so unchanged nodes keep their components (and the
      // charts keep their GPU state to animate from).
      setState('tree', reconcile(tree, { key: 'id', merge: true }));
      setState('rev', Number(msg.rev) || 0);
      break;
    }
    case 'error':
      pushToast('Handler error', String(msg.message ?? ''));
      break;
    // Both only under ui:serve. The connection keeps trying while the app is
    // full, but a page whose session has ended starts again only when asked.
    case 'busy':
      connection?.slowDown();
      setState('notice', { kind: 'busy', message: String(msg.message ?? '') });
      break;
    case 'ended':
      connection?.close();
      sessionKey.forget();
      setState('notice', { kind: 'ended', message: String(msg.message ?? '') });
      setState('status', 'ended');
      break;
    case 'download':
      downloadText(String(msg.text ?? ''), String(msg.filename ?? ''), String(msg.mime ?? ''));
      break;
    default:
      break;
  }
}

declare global {
  interface Window {
    /** Test fixture: render these messages instead of connecting to Eta. */
    __ETA_FIXTURE__?: Message[];
    /** Test fixture only: deliver a message as if Eta had sent it. */
    __ETA_SEND__?: (m: Message) => void;
  }
}

if (window.__ETA_FIXTURE__) {
  setState('status', 'live');
  for (const m of window.__ETA_FIXTURE__) onMessage(m);
  // Tests send later messages (an update after the first frame) through this.
  window.__ETA_SEND__ = onMessage;
} else {
  const live = Connection.fromLocation(sessionKey.value, {
    onMessage,
    onStatus: (s) => setState('status', s),
  });
  connection = live;
  setSender((m) => live.send(m));
}

const statusLabel: Record<Status, string> = {
  connecting: 'Connecting…',
  live: 'Live',
  reconnecting: 'Waiting for Eta…',
  ended: 'Stopped',
};

function App() {
  const title = () => str(state.tree?.p.title, 'Eta');
  createEffect(() => {
    document.title = title();
  });

  return (
    <div class={`app${info() ? ' info-open' : ''}${drawerOnCode() ? ' info-code' : ''}`}>
      <header class="app-header">
        {/* 'show-title #f on the window: the page shows its own heading, so
            the bar shows only the brand (the OS window keeps the title). */}
        <Show when={state.tree?.p['show-title'] !== false}>
          <span class="app-title">{title()}</span>
        </Show>
        <span class="app-brand">Eta</span>
        <Show when={!hostControls(location.search).look}>
          <select class="theme-select" aria-label="Theme" title="Theme" onChange={(e) => chooseLook(e.currentTarget.value as Look)}>
            <For each={LOOKS}>{(l) => <option value={l.value} selected={look() === l.value}>{l.label}</option>}</For>
          </select>
        </Show>
        <Show when={!hostControls(location.search).mode}>
          <button
            type="button"
            class="theme-toggle"
            aria-label={mode() === 'dark' ? 'Switch to light' : 'Switch to dark'}
            title={mode() === 'dark' ? 'Light' : 'Dark'}
            onClick={toggleMode}
          >
            <Show
              when={mode() === 'dark'}
              fallback={
                <svg width="16" height="16" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2" aria-hidden="true">
                  <path d="M21 12.8A9 9 0 1 1 11.2 3a7 7 0 0 0 9.8 9.8z" />
                </svg>
              }
            >
              <svg width="16" height="16" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2" aria-hidden="true">
                <circle cx="12" cy="12" r="4" />
                <path d="M12 2v2M12 20v2M4.9 4.9l1.4 1.4M17.7 17.7l1.4 1.4M2 12h2M20 12h2M4.9 19.1l1.4-1.4M17.7 6.3l1.4-1.4" />
              </svg>
            </Show>
          </button>
        </Show>
        <span class="app-status" role="status">
          <span class={`status-dot ${state.status}`} />
          {statusLabel[state.status]}
        </span>
      </header>
      <Show when={state.notice}>
        {(n) => (
          <div class="app-notice" role="alert">
            <span>{n().message || 'This page has stopped.'}</span>
            <Show when={n().kind === 'ended'} fallback={<span>Trying again…</span>}>
              <button type="button" onClick={() => location.reload()}>
                Reload
              </button>
            </Show>
          </div>
        )}
      </Show>
      <main class="app-body">
        <Show when={state.tree} fallback={<div class="app-empty">Waiting for the Eta program…</div>}>
          {(tree) => <Children node={tree()} />}
        </Show>
      </main>
      <InfoDrawer />
      <div class="toasts" aria-live="polite">
        <For each={state.toasts}>
          {(t) => (
            <div class="toast" role="alert">
              <div class="toast-title">{t.title}</div>
              {t.message}
            </div>
          )}
        </For>
      </div>
    </div>
  );
}

render(() => <App />, document.getElementById('root')!);
