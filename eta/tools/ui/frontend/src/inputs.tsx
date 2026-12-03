/**
 * Input elements: slider, select, toggle and file button. Each sends its
 * handler a `{ value }` payload (the file button sends `{ name, text }`);
 * std.ui unwraps it so Eta handlers receive plain values.
 */

import { For, createEffect, createSignal, onCleanup } from 'solid-js';
import type { UiNode } from './model';
import { emitHandler, isHandler, str } from './model';
import { formatValue } from './format';
import { snapToStep, throttle } from './util';

type NodeProps = { node: UiNode };

const num = (v: unknown, d: number) => (typeof v === 'number' && Number.isFinite(v) ? v : d);

let inputSeq = 0;

function send(node: UiNode, prop: string, value: unknown): void {
  const h = node.p[prop];
  if (isHandler(h)) emitHandler(h, { value });
}

/** Live updates while dragging are throttled to this interval. */
export const SLIDER_THROTTLE_MS = 120;

export function Slider(props: NodeProps) {
  const id = `eta-slider-${++inputSeq}`;
  const min = () => num(props.node.p.min, 0);
  const max = () => num(props.node.p.max, 1);
  const step = () => num(props.node.p.step, (max() - min()) / 100);
  const [local, setLocal] = createSignal(num(props.node.p.value, min()));
  const [dragging, setDragging] = createSignal(false);

  // Follow the server value unless the user is mid-drag.
  createEffect(() => {
    const v = num(props.node.p.value, min());
    if (!dragging()) setLocal(v);
  });

  const live = throttle((v: number) => send(props.node, 'on-change', v), SLIDER_THROTTLE_MS);
  onCleanup(() => live.cancel());

  const onInput = (ev: InputEvent & { currentTarget: HTMLInputElement }) => {
    const v = snapToStep(Number(ev.currentTarget.value), min(), max(), step());
    setDragging(true);
    setLocal(v);
    if (props.node.p.live !== false) live(v);
  };
  const onCommit = (ev: Event & { currentTarget: HTMLInputElement }) => {
    const v = snapToStep(Number(ev.currentTarget.value), min(), max(), step());
    live.cancel();
    setLocal(v);
    setDragging(false);
    send(props.node, 'on-change', v);
  };

  const pct = () => ((local() - min()) / Math.max(1e-12, max() - min())) * 100;

  return (
    <div class="field slider">
      <div class="field-head">
        <label for={id} class="field-label">{str(props.node.p.label)}</label>
        <span class="field-value num" data-testid="slider-value">
          {formatValue(local(), str(props.node.p.format, 'num'))}
        </span>
      </div>
      <input
        id={id}
        type="range"
        min={min()}
        max={max()}
        step={step()}
        value={local()}
        style={{ '--fill': `${pct()}%` }}
        onInput={onInput}
        onChange={onCommit}
      />
    </div>
  );
}

/** Options are strings or [value, label] pairs. */
export function parseOptions(v: unknown): { value: string; label: string }[] {
  if (!Array.isArray(v)) return [];
  return v.map((o) => {
    if (Array.isArray(o)) return { value: String(o[0]), label: String(o[1] ?? o[0]) };
    return { value: String(o), label: String(o) };
  });
}

export function Select(props: NodeProps) {
  const id = `eta-select-${++inputSeq}`;
  const options = () => parseOptions(props.node.p.options);
  return (
    <div class="field select">
      <label for={id} class="field-label">{str(props.node.p.label)}</label>
      <select
        id={id}
        value={str(props.node.p.value)}
        onChange={(ev) => send(props.node, 'on-change', ev.currentTarget.value)}
      >
        <For each={options()}>{(o) => <option value={o.value}>{o.label}</option>}</For>
      </select>
    </div>
  );
}

export function Toggle(props: NodeProps) {
  const id = `eta-toggle-${++inputSeq}`;
  return (
    <div class="field toggle">
      <input
        id={id}
        type="checkbox"
        role="switch"
        checked={props.node.p.value === true}
        onChange={(ev) => send(props.node, 'on-change', ev.currentTarget.checked)}
      />
      <label for={id} class="field-label">{str(props.node.p.label)}</label>
    </div>
  );
}

const readText = (file: Blob): Promise<string> =>
  new Promise((resolve, reject) => {
    const r = new FileReader();
    r.onload = () => resolve(String(r.result ?? ''));
    r.onerror = () => reject(r.error);
    r.readAsText(file);
  });

/** Largest file the file button reads and sends to Eta. */
export const FILE_MAX_BYTES = 1 << 20;

/**
 * A button that opens the browser's file picker and sends the chosen file's
 * name and text to Eta. Nothing is uploaded anywhere else; files over
 * FILE_MAX_BYTES are refused with an inline message.
 */
export function FileButton(props: NodeProps) {
  let input!: HTMLInputElement;
  const [problem, setProblem] = createSignal<string | null>(null);
  const onPick = async () => {
    const file = input.files?.[0];
    input.value = '';
    if (!file) return;
    if (file.size > FILE_MAX_BYTES) {
      setProblem(`${file.name} is larger than ${FILE_MAX_BYTES >> 20} MB`);
      return;
    }
    setProblem(null);
    const text = await readText(file);
    const h = props.node.p['on-load'];
    if (isHandler(h)) emitHandler(h, { name: file.name, text });
  };
  return (
    <div class="field file-button">
      <input
        ref={input}
        type="file"
        hidden
        accept={typeof props.node.p.accept === 'string' ? props.node.p.accept : undefined}
        onChange={() => void onPick()}
      />
      <button type="button" class="button" onClick={() => input.click()}>
        {str(props.node.p.label)}
      </button>
      {problem() && <span class="field-error" role="alert">{problem()}</span>}
    </div>
  );
}

/**
 * A text field. It sends `on-change` when the text is committed (Enter, or
 * leaving the field), not on every keystroke, and only if it changed.
 * Escape puts back the server's value. With `multiline` it is a text area,
 * where Enter starts a new line and Ctrl/Cmd+Enter commits.
 */
export function TextInput(props: NodeProps) {
  const id = `eta-input-${++inputSeq}`;
  const server = () => str(props.node.p.value);
  const [local, setLocal] = createSignal(server());
  const [editing, setEditing] = createSignal(false);

  // Follow the server value unless the user is typing.
  createEffect(() => {
    const v = server();
    if (!editing()) setLocal(v);
  });

  const commit = (v: string) => {
    setEditing(false);
    if (v !== server()) send(props.node, 'on-change', v);
  };
  const onKeyDown = (ev: KeyboardEvent & { currentTarget: HTMLInputElement | HTMLTextAreaElement }) => {
    if (ev.key === 'Escape') {
      setEditing(false);
      setLocal(server());
      ev.currentTarget.value = server();
    } else if (ev.key === 'Enter' && (!props.node.p.multiline || ev.ctrlKey || ev.metaKey)) {
      ev.preventDefault();
      commit(ev.currentTarget.value);
    }
  };
  const common = {
    id,
    placeholder: str(props.node.p.placeholder),
    onInput: (ev: InputEvent & { currentTarget: HTMLInputElement | HTMLTextAreaElement }) => {
      setEditing(true);
      setLocal(ev.currentTarget.value);
    },
    onBlur: (ev: FocusEvent & { currentTarget: HTMLInputElement | HTMLTextAreaElement }) => {
      if (editing()) commit(ev.currentTarget.value);
    },
    onKeyDown,
  };

  return (
    <div class="field text-input">
      <label for={id} class="field-label">{str(props.node.p.label)}</label>
      {props.node.p.multiline ? (
        <textarea {...common} rows={num(props.node.p.rows, 4)} value={local()} />
      ) : (
        <input {...common} type="text" value={local()} />
      )}
    </div>
  );
}
