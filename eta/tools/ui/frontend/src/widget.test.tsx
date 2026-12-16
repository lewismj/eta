// @vitest-environment jsdom
import { cleanup, render, screen } from '@solidjs/testing-library';
import { createStore, reconcile } from 'solid-js/store';
import { afterEach, describe, expect, it, vi } from 'vitest';
import type { UiNode } from './model';
import { NodeView } from './nodes';
import { captureSent, n } from './testing';
import { setWidgetImporter, type Emit, type WidgetMount } from './widget';

afterEach(cleanup);

const serve = (mount: unknown) => {
  const importer = vi.fn(async (_url: string) => ({ default: mount }));
  setWidgetImporter(importer);
  return importer;
};

/** Render a node that can then be replaced as a new frame from Eta would. */
function live(first: UiNode) {
  const [state, setState] = createStore<{ tree: UiNode }>({ tree: first });
  const view = render(() => <NodeView node={state.tree} />);
  return { ...view, next: (tree: UiNode) => setState('tree', reconcile(tree, { key: 'id', merge: true })) };
}

describe('package widgets', () => {
  it('load once from their own URL and draw into their element', async () => {
    const importer = serve(((el, p) => {
      el.textContent = `board ${p.position}`;
    }) satisfies WidgetMount);
    render(() => (
      <>
        <NodeView node={n('demo/board', { position: 'start' }, [], 'r/0')} />
        <NodeView node={n('demo/board', { position: 'end' }, [], 'r/1')} />
      </>
    ));
    expect(await screen.findByText('board start')).toBeTruthy();
    expect(screen.getByText('board end')).toBeTruthy();
    expect(importer).toHaveBeenCalledTimes(1);
    expect(new URL(importer.mock.calls[0][0]).pathname).toBe('/widgets/demo/board/');
  });

  it('are updated in place with plain props, however deep the change', async () => {
    const seen: unknown[] = [];
    const mounts = vi.fn();
    serve(((el, p) => {
      mounts();
      el.textContent = 'ready';
      seen.push(p.squares);
      return { update: (q) => void seen.push(q.squares) };
    }) satisfies WidgetMount);
    const ui = live(n('demo/board', { squares: [{ piece: 'K' }] }));
    await screen.findByText('ready');
    ui.next(n('demo/board', { squares: [{ piece: 'Q' }] }));
    expect(seen).toEqual([[{ piece: 'K' }], [{ piece: 'Q' }]]);
    expect(mounts).toHaveBeenCalledTimes(1);
  });

  it('without update are mounted again', async () => {
    const destroyed = vi.fn();
    serve(((el, p) => {
      el.append(`v${p.v}`);
      return { destroy: destroyed };
    }) satisfies WidgetMount);
    const ui = live(n('demo/board', { v: 1 }));
    await screen.findByText('v1');
    ui.next(n('demo/board', { v: 2 }));
    expect(screen.getByText('v2')).toBeTruthy();
    expect(destroyed).toHaveBeenCalledTimes(1);
  });

  it('send events to Eta, and ignore a handler that was not given', async () => {
    const sent = captureSent();
    let emit!: Emit;
    let props!: Record<string, unknown>;
    serve(((el, p, e) => {
      [props, emit] = [p, e];
      el.textContent = 'ready';
    }) satisfies WidgetMount);
    render(() => <NodeView node={n('demo/board', { 'on-move': { $h: 'r#on-move' } })} />);
    await screen.findByText('ready');
    emit(props['on-move'], { from: 'e2', to: 'e4' });
    emit(props['on-resign']);
    expect(sent).toEqual([{ type: 'event', h: 'r#on-move', data: { from: 'e2', to: 'e4' } }]);
  });

  it('are destroyed when removed or replaced by another type', async () => {
    const destroyed = vi.fn();
    serve(((el) => {
      el.textContent = 'ready';
      return { update() {}, destroy: destroyed };
    }) satisfies WidgetMount);
    const ui = live(n('demo/board', {}, [], 'r/x'));
    await screen.findByText('ready');
    ui.next(n('demo/clock', {}, [], 'r/x'));
    expect(destroyed).toHaveBeenCalledTimes(1);
    await screen.findByText('ready');
    ui.unmount();
    expect(destroyed).toHaveBeenCalledTimes(2);
  });

  it('that cannot load say so and leave the rest of the page alone', async () => {
    setWidgetImporter(async () => {
      throw new Error('404');
    });
    render(() => <NodeView node={n('row', {}, [n('demo/missing', {}, [], 'r/0'), n('text', { text: 'still here' }, [], 'r/1')])} />);
    expect((await screen.findByRole('alert')).textContent).toBe('demo/missing could not be shown: 404');
    expect(screen.getByText('still here')).toBeTruthy();
  });

  it('without a default export are an error', async () => {
    serve(undefined);
    render(() => <NodeView node={n('demo/empty')} />);
    expect((await screen.findByRole('alert')).textContent).toContain('no default export function');
  });

  it('that throw recover when their props change', async () => {
    const log = vi.spyOn(console, 'error').mockImplementation(() => {});
    serve(((el, p) => {
      if (p.position === 'bad') throw new Error('not a position');
      el.textContent = `at ${p.position}`;
    }) satisfies WidgetMount);
    const ui = live(n('demo/board', { position: 'bad' }));
    expect((await screen.findByRole('alert')).textContent).toContain('not a position');
    ui.next(n('demo/board', { position: 'e4' }));
    expect(screen.getByText('at e4')).toBeTruthy();
    expect(screen.queryByRole('alert')).toBeNull();
    log.mockRestore();
  });
});
