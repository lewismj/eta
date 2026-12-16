import { Show, createEffect, createSignal, onCleanup } from 'solid-js';
import type { UiNode } from './model';
import { emitHandler, isHandler } from './model';
import { boxStyle } from './layout';

/**
 * Elements drawn by a package's own JavaScript (`ui:register-widget!`).
 *
 * Their type has the form "package/name". The module is served by the Eta
 * process at widgets/<package>/<name>/ and its default export is a
 * WidgetMount. This interface is public: packages depend on it, so it uses
 * plain DOM and values only, nothing of Solid.
 */
export interface WidgetView {
  /** New props. Without this method the widget is destroyed and mounted again. */
  update?(props: Record<string, unknown>): void;
  /** Release timers, listeners on window, and so on. The element is emptied for you. */
  destroy?(): void;
}

/** Call the Eta handler in a prop, e.g. emit(props['on-move'], { from, to }). */
export type Emit = (handler: unknown, data?: Record<string, unknown>) => void;

export type WidgetMount = (el: HTMLElement, props: Record<string, unknown>, emit: Emit) => WidgetView | void;

type Importer = (url: string) => Promise<{ default?: unknown }>;
let importer: Importer = (url) => import(/* @vite-ignore */ url);

/** Tests only: replace the browser's import(). */
export function setWidgetImporter(f: Importer): void {
  importer = f;
  modules.clear();
}

const modules = new Map<string, Promise<WidgetMount>>();

function loadWidget(type: string): Promise<WidgetMount> {
  let loading = modules.get(type);
  if (!loading) {
    loading = importer(new URL(`widgets/${type}/`, document.baseURI).href).then((m) => {
      if (typeof m.default !== 'function') throw new Error('its module has no default export function');
      return m.default as WidgetMount;
    });
    modules.set(type, loading);
    // Let a later element of this type try again.
    loading.catch(() => modules.delete(type));
  }
  return loading;
}

const emit: Emit = (handler, data = {}) => {
  if (isHandler(handler)) emitHandler(handler, data);
};

/**
 * A plain copy of a prop value: the widget never holds (or changes) the
 * page's reactive store, and reading every field here is what makes the
 * effect below run when any of them changes. Typed arrays are shared.
 */
function plain(v: unknown): unknown {
  if (Array.isArray(v)) return v.map(plain);
  if (v !== null && typeof v === 'object' && !ArrayBuffer.isView(v)) {
    return Object.fromEntries(Object.entries(v).map(([k, x]) => [k, plain(x)]));
  }
  return v;
}

const reason = (e: unknown) => (e instanceof Error ? e.message : String(e));

function Mounted(props: { type: string; node: UiNode }) {
  let host!: HTMLDivElement;
  let view: WidgetView | null = null;
  let disposed = false;
  const [mount, setMount] = createSignal<WidgetMount | null>(null);
  const [error, setError] = createSignal<string | null>(null);

  const destroy = () => {
    const old = view;
    view = null;
    try {
      old?.destroy?.();
    } catch (e) {
      console.error(`eta-ui: ${props.type}: destroy failed`, e);
    }
    host.replaceChildren();
  };

  loadWidget(props.type).then(
    (m) => {
      if (!disposed) setMount(() => m);
    },
    (e) => {
      if (!disposed) setError(reason(e));
    },
  );

  createEffect(() => {
    const p = plain(props.node.p) as Record<string, unknown>;
    const m = mount();
    if (!m) return;
    try {
      if (view?.update) {
        view.update(p);
      } else {
        destroy();
        view = m(host, p, emit) ?? {};
      }
      setError(null);
    } catch (e) {
      // Only this element fails; the next change of its props tries again.
      console.error(`eta-ui: ${props.type}`, e);
      destroy();
      setError(reason(e));
    }
  });

  onCleanup(() => {
    disposed = true;
    destroy();
  });

  return (
    <div class="widget" style={boxStyle(props.node.p)}>
      <div class="widget-host" ref={host} />
      <Show when={error()}>
        {(message) => (
          <div class="text critical" role="alert">
            {props.type} could not be shown: {message()}
          </div>
        )}
      </Show>
      <Show when={!mount() && !error()}>
        <div class="text muted">Loading {props.type}…</div>
      </Show>
    </div>
  );
}

export function Widget(props: { node: UiNode }) {
  return (
    <Show when={props.node.t} keyed>
      {(type) => <Mounted type={type} node={props.node} />}
    </Show>
  );
}
