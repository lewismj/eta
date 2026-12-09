import { Component, For, JSX, Show, createEffect } from 'solid-js';
import { Dynamic } from 'solid-js/web';
import type { UiNode } from './model';
import { emitHandler, isHandler, str } from './model';
import { formatValue } from './format';
import { Plot } from './chart/Plot';
import { Heatmap } from './chart/Heatmap';
import { Surface } from './chart/Surface';
import { Dag } from './chart/Dag';
import { FileButton, Slider, Select, TextInput, Toggle } from './inputs';
import { Table } from './Table';
import { InfoButton, hasInfo } from './info';
import { renderMarkdown, typesetMath } from './markdown';
import { Icon, hasIcon } from './icons';

type NodeProps = { node: UiNode };

export function Children(props: NodeProps) {
  return <For each={props.node.c}>{(child) => <NodeView node={child} />}</For>;
}

/** Common sizing props: 'width (px), 'flex (grow factor), 'height (px). */
function boxStyle(p: Record<string, unknown>): JSX.CSSProperties {
  const s: JSX.CSSProperties = {};
  if (typeof p.width === 'number') {
    s.width = `${p.width}px`;
    s.flex = 'none';
  }
  if (typeof p.height === 'number') s.height = `${p.height}px`;
  // 'flex 0 means "size to content".
  if (typeof p.flex === 'number') s.flex = p.flex === 0 ? 'none' : `${p.flex} 1 0`;
  // 'align: cross-axis alignment of the children ("start", "center", "end").
  if (p.align === 'start' || p.align === 'center' || p.align === 'end') {
    s['align-items'] = p.align === 'center' ? 'center' : `flex-${p.align}`;
  }
  return s;
}

const Row: Component<NodeProps> = (props) => (
  <div class="row" style={{ flex: '1 1 0', ...boxStyle(props.node.p) }}>
    <Children node={props.node} />
  </div>
);

const Column: Component<NodeProps> = (props) => (
  <div class="column" style={{ flex: '1 1 0', ...boxStyle(props.node.p) }}>
    <Children node={props.node} />
  </div>
);

/** One entry of a tab bar: `[id, label]` from Eta, or a bare id. */
export function parseTabs(v: unknown): { id: string; label: string }[] {
  if (!Array.isArray(v)) return [];
  return v.map((t) => (Array.isArray(t) ? { id: String(t[0]), label: String(t[1] ?? t[0]) } : { id: String(t), label: String(t) }));
}

/**
 * A tab bar over the active tab's content. Eta builds only the active tab,
 * so the children are that tab; choosing another tab sends its id to
 * 'on-change. Arrow keys move between tabs (WAI-ARIA tabs pattern).
 */
const Tabs: Component<NodeProps> = (props) => {
  const tabs = () => parseTabs(props.node.p.tabs);
  const active = () => str(props.node.p.value, tabs()[0]?.id ?? '');
  const choose = (id: string) => {
    if (id === active()) return;
    const h = props.node.p['on-change'];
    if (isHandler(h)) emitHandler(h, { value: id });
  };
  const onKey = (ev: KeyboardEvent, i: number) => {
    const n = tabs().length;
    const next = ev.key === 'ArrowRight' ? (i + 1) % n : ev.key === 'ArrowLeft' ? (i + n - 1) % n : -1;
    if (next < 0) return;
    ev.preventDefault();
    choose(tabs()[next].id);
    const bar = (ev.currentTarget as HTMLElement).parentElement;
    (bar?.children[next] as HTMLElement | undefined)?.focus();
  };
  return (
    <div class="tabs" style={{ flex: '1 1 0', ...boxStyle(props.node.p) }}>
      <div class="tab-bar" role="tablist">
        <For each={tabs()}>
          {(t, i) => (
            <button
              type="button"
              role="tab"
              class="tab"
              id={`${props.node.id}-tab-${t.id}`}
              aria-selected={t.id === active()}
              tabindex={t.id === active() ? 0 : -1}
              onClick={() => choose(t.id)}
              onKeyDown={(ev) => onKey(ev, i())}
            >
              {t.label}
            </button>
          )}
        </For>
      </div>
      <div class="tab-panel" role="tabpanel" aria-labelledby={`${props.node.id}-tab-${active()}`}>
        <Children node={props.node} />
      </div>
    </div>
  );
};

/**
 * A panel, or a card, with an optional 'title and 'icon (a name from
 * icons.tsx, drawn before the title). A card given 'on-click is itself the control: the
 * whole card is clickable and keyboard-focusable (Enter or Space), with no
 * button inside it. Clicks on controls inside the card (an info button, say)
 * stay with those controls.
 */
const Panel: Component<NodeProps> = (props) => {
  const clickable = () => props.node.t === 'card' && isHandler(props.node.p['on-click']);
  const fire = () => {
    const h = props.node.p['on-click'];
    if (isHandler(h)) emitHandler(h);
  };
  const onClick = (ev: MouseEvent) => {
    if (!clickable()) return;
    if ((ev.target as HTMLElement).closest('button, input, select, textarea, a') !== null) return;
    fire();
  };
  const onKey = (ev: KeyboardEvent) => {
    if (!clickable() || ev.target !== ev.currentTarget) return;
    if (ev.key === 'Enter' || ev.key === ' ') {
      ev.preventDefault();
      fire();
    }
  };
  return (
    <section
      class={props.node.t === 'card' ? (clickable() ? 'card clickable' : 'card') : 'panel'}
      style={boxStyle(props.node.p)}
      role={clickable() ? 'button' : undefined}
      tabindex={clickable() ? 0 : undefined}
      aria-label={clickable() ? str(props.node.p.title) || undefined : undefined}
      onClick={onClick}
      onKeyDown={onKey}
    >
      <Show when={str(props.node.p.title) || hasInfo(props.node.p) || hasIcon(props.node.p.icon)}>
        <div class="panel-head">
          <div class="panel-heading">
            <Show when={hasIcon(props.node.p.icon)}>
              <Icon name={str(props.node.p.icon)} />
            </Show>
            <div class="panel-title">{str(props.node.p.title)}</div>
          </div>
          <InfoButton id={props.node.id} title={str(props.node.p.title)} p={props.node.p as Record<string, unknown>} />
        </div>
      </Show>
      <Children node={props.node} />
    </section>
  );
};

/** A box floating over the page, pinned to a corner of the window. */
const CORNERS = ['bottom-right', 'bottom-left', 'top-right', 'top-left'];
const Float: Component<NodeProps> = (props) => {
  const corner = () => {
    const c = str(props.node.p.corner);
    return CORNERS.includes(c) ? c : 'bottom-right';
  };
  return (
    <aside
      class={`float float-${corner()}`}
      role="status"
      aria-live="polite"
      style={typeof props.node.p.width === 'number' ? { width: `${props.node.p.width}px` } : {}}
    >
      <Show when={str(props.node.p.title)}>
        <div class="float-title">{str(props.node.p.title)}</div>
      </Show>
      <Children node={props.node} />
    </aside>
  );
};

const Heading: Component<NodeProps> = (props) => <h2 class="heading">{str(props.node.p.text)}</h2>;

// 'muted dims the text; 'tone "critical" marks it as an error.
const Text: Component<NodeProps> = (props) => (
  <p
    class={`text${props.node.p.muted === true ? ' muted' : ''}${props.node.p.tone === 'critical' ? ' critical' : ''}`}
    role={props.node.p.tone === 'critical' ? 'alert' : undefined}
  >
    {str(props.node.p.text)}
  </p>
);

/**
 * Markdown in the page (the same dialect as panel help, with $...$ and
 * $$...$$ maths), for live explanations such as a derived formula.
 * 'tone "critical" | "good" | "warning" tints its left rule.
 */
export const Markdown: Component<NodeProps> = (props) => {
  let el!: HTMLDivElement;
  createEffect(() => {
    el.innerHTML = renderMarkdown(str(props.node.p.text));
    void typesetMath(el);
  });
  const tone = () => str(props.node.p.tone);
  return <div class={`markdown inline-markdown${tone() ? ` tone-${tone()}` : ''}`} style={boxStyle(props.node.p)} ref={el} />;
};

/**
 * Progress of a computation: 'label, 'value (0..1, or none for "working"),
 * 'detail (e.g. "140 / 240 months - 6 actors"), 'tone "critical" on failure.
 * A finished bar (value 1) settles to a quiet full track.
 */
export const Progress: Component<NodeProps> = (props) => {
  const value = () => {
    const v = props.node.p.value;
    return typeof v === 'number' && Number.isFinite(v) ? Math.min(1, Math.max(0, v)) : null;
  };
  const cls = () =>
    [
      'progress',
      value() === null ? 'indeterminate' : '',
      value() === 1 ? 'complete' : '',
      props.node.p.tone === 'critical' ? 'critical' : '',
    ]
      .filter(Boolean)
      .join(' ');
  return (
    <div class={cls()} style={boxStyle(props.node.p)}>
      <div class="progress-head">
        <span class="progress-label">{str(props.node.p.label)}</span>
        <span class="progress-detail num">{str(props.node.p.detail)}</span>
      </div>
      <div
        class="progress-track"
        role="progressbar"
        aria-label={str(props.node.p.label)}
        aria-valuemin={0}
        aria-valuemax={100}
        aria-valuenow={value() === null ? undefined : Math.round(value()! * 100)}
      >
        <div class="progress-fill" style={{ width: value() === null ? '35%' : `${value()! * 100}%` }} />
      </div>
    </div>
  );
};

const Stat: Component<NodeProps> = (props) => (
  <div class="stat">
    <span class="stat-label">{str(props.node.p.label)}</span>
    <span class="stat-value num">
      {formatValue(props.node.p.value, str(props.node.p.format, 'num'))}
    </span>
  </div>
);

const Kv: Component<NodeProps> = (props) => {
  const rows = () => (Array.isArray(props.node.p.rows) ? (props.node.p.rows as unknown[][]) : []);
  return (
    <dl class="kv">
      <For each={rows()}>
        {(r) => (
          <>
            <dt>{formatValue(r[0])}</dt>
            <dd>{formatValue(r[1], str(props.node.p.format, 'num'))}</dd>
          </>
        )}
      </For>
    </dl>
  );
};

const Button: Component<NodeProps> = (props) => (
  <button
    class={
      props.node.p.variant === 'primary'
        ? 'button primary'
        : props.node.p.variant === 'highlight'
          ? 'button highlight'
          : 'button'
    }
    disabled={props.node.p.disabled === true}
    onClick={() => {
      const h = props.node.p['on-click'];
      if (props.node.p.disabled !== true && isHandler(h)) emitHandler(h);
    }}
  >
    {str(props.node.p.label)}
  </button>
);

const Divider: Component<NodeProps> = () => <div class="divider" />;
const Spacer: Component<NodeProps> = () => <div class="spacer" />;

const Unknown: Component<NodeProps> = (props) => (
  <div class="text muted">Unknown element: {props.node.t}</div>
);

const registry: Record<string, Component<NodeProps>> = {
  row: Row,
  column: Column,
  panel: Panel,
  card: Panel,
  heading: Heading,
  text: Text,
  markdown: Markdown,
  progress: Progress,
  float: Float,
  stat: Stat,
  kv: Kv,
  button: Button,
  divider: Divider,
  spacer: Spacer,
  plot: Plot,
  heatmap: Heatmap,
  surface: Surface,
  dag: Dag,
  table: Table,
  slider: Slider,
  select: Select,
  toggle: Toggle,
  'file-button': FileButton,
  'text-input': TextInput,
  tabs: Tabs,
};

export function NodeView(props: NodeProps) {
  return <Dynamic component={registry[props.node.t] ?? Unknown} node={props.node} />;
}
