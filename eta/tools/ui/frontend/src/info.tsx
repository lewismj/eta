/**
 * Panel help: any panel, card, chart or table with an 'info property (a
 * markdown string) or a 'source property (Eta excerpts from ui:source) gets
 * an ⓘ button in its header that opens a drawer on the right. With both,
 * the drawer has Explain and Code tabs; the chosen tab is kept as the
 * presenter moves between panels. The drawer does not cover the app, so a
 * demo keeps running while it is open; Esc or the close button dismisses it.
 */

import { For, Show, createEffect, createSignal, onCleanup, onMount } from 'solid-js';
import { highlightEta } from './highlight';
import { renderMarkdown, typesetMath } from './markdown';

/** One excerpt: a top-level definition from an Eta file. */
export interface SourceSnippet {
  file: string;
  name: string;
  code: string;
}

interface InfoContent {
  /** Owner node id: clicking the same ⓘ again closes the drawer. */
  id: string;
  title: string;
  markdown: string | null;
  source: SourceSnippet[];
}

export type InfoTab = 'explain' | 'code';

const [info, setInfo] = createSignal<InfoContent | null>(null);
const [tab, setTab] = createSignal<InfoTab>('explain');
export { info, tab, setTab };

export const closeInfo = () => setInfo(null);

const markdownOf = (p: Record<string, unknown>): string | null =>
  typeof p.info === 'string' && p.info.trim() !== '' ? p.info : null;

/** The 'source property as snippets, dropping anything malformed. */
export function sourceOf(p: Record<string, unknown>): SourceSnippet[] {
  const raw = p.source;
  if (!Array.isArray(raw)) return [];
  return raw.flatMap((s) => {
    if (!s || typeof s !== 'object') return [];
    const o = s as Record<string, unknown>;
    if (typeof o.code !== 'string' || o.code.trim() === '') return [];
    return [{ file: typeof o.file === 'string' ? o.file : '', name: typeof o.name === 'string' ? o.name : '', code: o.code }];
  });
}

export function hasInfo(p: Record<string, unknown>): boolean {
  return markdownOf(p) !== null || sourceOf(p).length > 0;
}

/** The tab to show: the chosen one when the content has it, else the other. */
export function effectiveTab(c: InfoContent, chosen: InfoTab): InfoTab {
  if (chosen === 'code' && c.source.length > 0) return 'code';
  if (chosen === 'explain' && c.markdown !== null) return 'explain';
  return c.markdown !== null ? 'explain' : 'code';
}

/** True while the drawer is open on its (wider) Code tab. */
export function drawerOnCode(): boolean {
  const c = info();
  return !!c && effectiveTab(c, tab()) === 'code';
}

const sameSource = (a: SourceSnippet[], b: SourceSnippet[]) =>
  a.length === b.length && a.every((x, i) => x.code === b[i].code && x.name === b[i].name && x.file === b[i].file);

/**
 * After the drawer opens the page lays out beside it (see .app.info-open);
 * bring the panel that was asked about into view once that has happened.
 */
function revealOwner(button: HTMLElement) {
  const owner = button.closest('section, .panel, .card') as HTMLElement | null;
  if (!owner || typeof owner.scrollIntoView !== 'function') return;
  setTimeout(() => owner.scrollIntoView({ block: 'nearest', inline: 'nearest', behavior: 'smooth' }), 30);
}

export function InfoButton(props: { id: string; title: string; p: Record<string, unknown> }) {
  const open = () => info()?.id === props.id;
  // Keep an open drawer in step with its panel: the text can be live (a
  // breakdown for the selected counterparty) and the title can change.
  createEffect(() => {
    const c = info();
    if (!c || c.id !== props.id) return;
    const markdown = markdownOf(props.p);
    const source = sourceOf(props.p);
    if (c.title !== props.title || c.markdown !== markdown || !sameSource(c.source, source)) {
      setInfo({ id: props.id, title: props.title, markdown, source });
    }
  });
  return (
    <Show when={hasInfo(props.p)}>
      <button
        type="button"
        class={open() ? 'info-button open' : 'info-button'}
        aria-label={`About ${props.title || 'this panel'}`}
        aria-expanded={open()}
        title="About this panel"
        onClick={(ev) => {
          ev.stopPropagation();
          const opening = !open();
          setInfo(
            opening
              ? { id: props.id, title: props.title, markdown: markdownOf(props.p), source: sourceOf(props.p) }
              : null,
          );
          if (opening) revealOwner(ev.currentTarget);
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
  let explain!: HTMLDivElement;
  onMount(() => {
    const onKey = (ev: KeyboardEvent) => {
      if (ev.key === 'Escape' && info()) closeInfo();
    };
    window.addEventListener('keydown', onKey);
    onCleanup(() => window.removeEventListener('keydown', onKey));
  });
  const shown = () => {
    const c = info();
    return c ? effectiveTab(c, tab()) : 'explain';
  };
  const both = () => {
    const c = info();
    return !!c && c.markdown !== null && c.source.length > 0;
  };
  createEffect(() => {
    const c = info();
    if (!c || !explain || shown() !== 'explain' || c.markdown === null) return;
    explain.innerHTML = renderMarkdown(withoutRepeatedTitle(c.markdown, c.title));
    void typesetMath(explain);
  });
  createEffect(() => {
    info();
    shown();
    if (body) body.scrollTop = 0;
  });
  return (
    <aside
      class={`info-drawer${info() ? ' open' : ''}${info() && shown() === 'code' ? ' code' : ''}`}
      aria-hidden={!info()}
      aria-labelledby="info-title"
    >
      <header class="info-head">
        <h1 id="info-title">{info()?.title ?? ''}</h1>
        <button type="button" class="info-close" aria-label="Close" onClick={closeInfo}>
          <svg width="16" height="16" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2" aria-hidden="true">
            <path d="M6 6l12 12M18 6L6 18" stroke-linecap="round" />
          </svg>
        </button>
      </header>
      <Show when={both()}>
        <div class="info-tabs" role="tablist">
          <button type="button" role="tab" class="info-tab" aria-selected={shown() === 'explain'} onClick={() => setTab('explain')}>
            Explain
          </button>
          <button type="button" role="tab" class="info-tab" aria-selected={shown() === 'code'} onClick={() => setTab('code')}>
            Code
          </button>
        </div>
      </Show>
      <div class="info-body" ref={body}>
        <div class="markdown" ref={explain} hidden={shown() !== 'explain'} />
        <Show when={shown() === 'code'}>
          <For each={info()?.source ?? []}>
            {(s) => (
              <figure class="code-snippet">
                <figcaption>
                  <span class="code-file">{s.file}</span>
                  <span class="code-name">{s.name}</span>
                </figcaption>
                <pre class="code"><code innerHTML={highlightEta(s.code)} /></pre>
              </figure>
            )}
          </For>
        </Show>
      </div>
    </aside>
  );
}
