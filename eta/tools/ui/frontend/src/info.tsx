/**
 * Panel help: any panel, card, chart or table with an 'info property (a
 * markdown string) gets an ⓘ button in its header that opens a drawer on
 * the right. The drawer does not cover the app, so a demo keeps running
 * while the explanation is open; Esc or the close button dismisses it.
 */

import { Show, createEffect, createSignal, onCleanup, onMount } from 'solid-js';
import { renderMarkdown, typesetMath } from './markdown';

interface InfoContent {
  /** Owner node id: clicking the same ⓘ again closes the drawer. */
  id: string;
  title: string;
  markdown: string;
}

const [info, setInfo] = createSignal<InfoContent | null>(null);
export { info };

export const closeInfo = () => setInfo(null);

export function hasInfo(p: Record<string, unknown>): boolean {
  return typeof p.info === 'string' && p.info.trim() !== '';
}

export function InfoButton(props: { id: string; title: string; info: unknown }) {
  const open = () => info()?.id === props.id;
  return (
    <Show when={typeof props.info === 'string' && props.info.trim() !== ''}>
      <button
        type="button"
        class={open() ? 'info-button open' : 'info-button'}
        aria-label={`About ${props.title || 'this panel'}`}
        aria-expanded={open()}
        title="About this panel"
        onClick={(ev) => {
          ev.stopPropagation();
          setInfo(open() ? null : { id: props.id, title: props.title, markdown: String(props.info) });
        }}
      >
        <svg width="16" height="16" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2" aria-hidden="true">
          <circle cx="12" cy="12" r="9.5" />
          <path d="M12 11v6" stroke-linecap="round" />
          <circle cx="12" cy="7.5" r="0.6" fill="currentColor" />
        </svg>
      </button>
    </Show>
  );
}

/** Drop a leading `# heading` that only repeats the drawer title. */
export function withoutRepeatedTitle(markdown: string, title: string): string {
  const m = /^\s*#\s+(.+)\r?\n?/.exec(markdown);
  const norm = (s: string) => s.trim().toLowerCase();
  return m && norm(m[1]) === norm(title) ? markdown.slice(m[0].length) : markdown;
}

export function InfoDrawer() {
  let body!: HTMLDivElement;
  onMount(() => {
    const onKey = (ev: KeyboardEvent) => {
      if (ev.key === 'Escape' && info()) closeInfo();
    };
    window.addEventListener('keydown', onKey);
    onCleanup(() => window.removeEventListener('keydown', onKey));
  });
  createEffect(() => {
    const c = info();
    if (!c || !body) return;
    body.innerHTML = renderMarkdown(withoutRepeatedTitle(c.markdown, c.title));
    body.scrollTop = 0;
    void typesetMath(body);
  });
  return (
    <aside class={info() ? 'info-drawer open' : 'info-drawer'} aria-hidden={!info()} aria-labelledby="info-title">
      <header class="info-head">
        <h1 id="info-title">{info()?.title ?? ''}</h1>
        <button type="button" class="info-close" aria-label="Close" onClick={closeInfo}>
          <svg width="16" height="16" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2" aria-hidden="true">
            <path d="M6 6l12 12M18 6L6 18" stroke-linecap="round" />
          </svg>
        </button>
      </header>
      <div class="info-body markdown" ref={body} />
    </aside>
  );
}
