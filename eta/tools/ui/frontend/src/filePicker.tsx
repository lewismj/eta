/**
 * The file picker: the machine's places as a tree on the left (home, each
 * drive, network drives under Network), the open folder's contents on the
 * right, and a box to type a path. Used from Eta as ui:file-picker
 * (std/ui/files.eta), which reads the folders and keeps the picker's place;
 * this only draws it and says what was asked for.
 *
 * In the list: the arrow keys, Home, End, Page Up and Page Down move;
 * Enter or a double click opens (a folder) or chooses (a file); Backspace
 * goes up; typing the start of a name jumps to the first that matches, and
 * typing on within a moment extends what is matched. The filter box keeps
 * only the names holding its text.
 *
 * Props: title, mode ("file", "files" or "folder"), folder, can-go-up,
 * entries ([name, "folder" | "file", changed-ms | null, size | null]),
 * marked (names in this folder marked in "files" mode), marked-count,
 * problem, note, places (tree nodes {label, path, kind, open, children}),
 * and the handlers on-open {name}, on-go {path}, on-up, on-home,
 * on-toggle {path}, on-choose and on-cancel.
 */

import { For, Show, createEffect, createMemo, createSignal, on, onCleanup, onMount } from 'solid-js';
import type { Component } from 'solid-js';
import type { LucideProps } from 'lucide-solid';
import ArrowUp from 'lucide-solid/icons/arrow-up';
import ChevronDown from 'lucide-solid/icons/chevron-down';
import ChevronRight from 'lucide-solid/icons/chevron-right';
import Disc from 'lucide-solid/icons/disc';
import FileIcon from 'lucide-solid/icons/file';
import FileText from 'lucide-solid/icons/file-text';
import Folder from 'lucide-solid/icons/folder';
import FolderOpen from 'lucide-solid/icons/folder-open';
import HardDrive from 'lucide-solid/icons/hard-drive';
import House from 'lucide-solid/icons/house';
import Network from 'lucide-solid/icons/network';
import Server from 'lucide-solid/icons/server';
import Usb from 'lucide-solid/icons/usb';
import type { UiNode } from './model';
import { emitHandler, isHandler, str } from './model';

type NodeProps = { node: UiNode };

/** Typed letters within this long of each other make one search. */
export const TYPE_AHEAD_MS = 800;
/** Rows Page Up and Page Down move by. */
const PAGE = 10;

export type Entry = { name: string; folder: boolean; changed: number | null; size: number | null };

export type Place = { label: string; path: string; kind: string; open: boolean; children: Place[] };

/** The entries from the wire, skipping any that are malformed. */
export function entriesOf(v: unknown): Entry[] {
  if (!Array.isArray(v)) return [];
  const out: Entry[] = [];
  for (const e of v) {
    if (!Array.isArray(e) || typeof e[0] !== 'string') continue;
    out.push({
      name: e[0],
      folder: e[1] === 'folder',
      changed: typeof e[2] === 'number' ? e[2] : null,
      size: typeof e[3] === 'number' ? e[3] : null,
    });
  }
  return out;
}

export function placesOf(v: unknown): Place[] {
  if (!Array.isArray(v)) return [];
  return v
    .filter((p): p is Record<string, unknown> => p !== null && typeof p === 'object')
    .map((p) => ({
      label: str(p.label),
      path: str(p.path),
      kind: str(p.kind, 'folder'),
      open: p.open === true,
      children: placesOf(p.children),
    }));
}

/** A size as people read it: 950 B, 12 KB, 3.4 MB. */
export function sizeText(n: number | null): string {
  if (n === null || !Number.isFinite(n) || n < 0) return '';
  const units = ['B', 'KB', 'MB', 'GB', 'TB'];
  let v = n;
  let i = 0;
  while (v >= 1024 && i < units.length - 1) {
    v /= 1024;
    i++;
  }
  return i === 0 ? `${v} B` : `${v < 10 ? v.toFixed(1) : Math.round(v)} ${units[i]}`;
}

/** When a file changed, in local time: 2026-12-21 14:05. */
export function changedText(ms: number | null): string {
  if (ms === null || !Number.isFinite(ms)) return '';
  const d = new Date(ms);
  const two = (n: number) => String(n).padStart(2, '0');
  return `${d.getFullYear()}-${two(d.getMonth() + 1)}-${two(d.getDate())} ${two(d.getHours())}:${two(d.getMinutes())}`;
}

/**
 * The row typing `typed` should go to: the first name from `from` on
 * (wrapping round) that starts with it, capitals or not; failing that, the
 * first that holds it; else -1.
 */
export function matchFrom(names: string[], typed: string, from: number): number {
  const t = typed.toLowerCase();
  if (t === '' || names.length === 0) return -1;
  const order = names.map((_, i) => (from + i) % names.length);
  const starts = order.find((i) => names[i].toLowerCase().startsWith(t));
  if (starts !== undefined) return starts;
  const holds = order.find((i) => names[i].toLowerCase().includes(t));
  return holds ?? -1;
}

const TEXT_ENDINGS = ['.txt', '.md', '.csv', '.tsv', '.json', '.eta', '.log', '.pgn', '.epd', '.toml', '.yaml', '.yml', '.xml'];

function fileIcon(name: string): Component<LucideProps> {
  const low = name.toLowerCase();
  return TEXT_ENDINGS.some((e) => low.endsWith(e)) ? FileText : FileIcon;
}

function placeIcon(kind: string, open: boolean): Component<LucideProps> {
  switch (kind) {
    case 'home':
      return House;
    case 'fixed':
      return HardDrive;
    case 'removable':
      return Usb;
    case 'cdrom':
      return Disc;
    case 'network':
      return Server;
    case 'network-group':
      return Network;
    default:
      return open ? FolderOpen : Folder;
  }
}

/** Paths compared as a file system might: no trailing separator, Windows' without capitals. */
export function samePath(a: string, b: string): boolean {
  const norm = (p: string) => {
    const t = p.length > 1 ? p.replace(/[\\/]+$/, '') : p;
    return /^[A-Za-z]:/.test(t) || t.startsWith('\\\\') ? t.replace(/\//g, '\\').toLowerCase() : t;
  };
  return norm(a) === norm(b);
}

let pickerSeq = 0;

export function FilePicker(props: NodeProps) {
  const id = `eta-files-${++pickerSeq}`;
  const p = () => props.node.p;
  const send = (name: string, data: Record<string, unknown> = {}) => {
    const h = p()[name];
    if (isHandler(h)) emitHandler(h, data);
  };

  const mode = () => str(p().mode, 'file');
  const folder = () => str(p().folder);
  const [filter, setFilter] = createSignal('');
  const all = createMemo(() => entriesOf(p().entries));
  const shown = createMemo(() => {
    const f = filter().toLowerCase();
    return f === '' ? all() : all().filter((e) => e.name.toLowerCase().includes(f));
  });
  const marked = createMemo(() => new Set(Array.isArray(p().marked) ? (p().marked as unknown[]).map((m) => str(m)) : []));
  const markedCount = () => (typeof p()['marked-count'] === 'number' ? (p()['marked-count'] as number) : 0);

  const [at, setAt] = createSignal(0);
  const [typed, setTyped] = createSignal('');
  const [path, setPath] = createSignal(folder());
  let typedTimer: ReturnType<typeof setTimeout> | undefined;
  let list!: HTMLDivElement;
  onCleanup(() => clearTimeout(typedTimer));

  // A new folder: back to its first row, its path in the box, no filter,
  // and the list keeps the keys if it had them.
  createEffect(
    on(folder, (now) => {
      setPath(now);
      setFilter('');
      setAt(0);
      setTyped('');
    }),
  );
  createEffect(() => {
    const n = shown().length;
    if (at() >= n) setAt(Math.max(0, n - 1));
  });
  onMount(() => list.focus({ preventScroll: true }));

  const rowId = (i: number) => `${id}-row-${i}`;
  const go = (i: number) => {
    const n = shown().length;
    if (n === 0) return;
    const next = Math.min(n - 1, Math.max(0, i));
    setAt(next);
    document.getElementById(rowId(next))?.scrollIntoView?.({ block: 'nearest' });
  };
  const open = (i: number) => {
    const e = shown()[i];
    if (e) send('on-open', { name: e.name });
  };
  const up = () => {
    if (p()['can-go-up'] !== false) send('on-up');
  };

  const onKey = (ev: KeyboardEvent) => {
    const k = ev.key;
    const n = shown().length;
    if (k === 'ArrowDown') go(at() + 1);
    else if (k === 'ArrowUp') go(at() - 1);
    else if (k === 'Home') go(0);
    else if (k === 'End') go(n - 1);
    else if (k === 'PageDown') go(at() + PAGE);
    else if (k === 'PageUp') go(at() - PAGE);
    else if (k === 'Enter') open(at());
    else if (k === 'Backspace') {
      if (typed() !== '') setTyped(typed().slice(0, -1));
      else up();
    } else if (k === 'Escape') {
      if (typed() !== '') setTyped('');
      else send('on-cancel');
    } else if (k.length === 1 && !ev.ctrlKey && !ev.metaKey && !ev.altKey) {
      // The same letter again moves on to the next name with it; otherwise
      // the letters build up into one search.
      const sameAgain = typed().length === 1 && typed() === k.toLowerCase();
      const next = sameAgain ? typed() : typed() + k.toLowerCase();
      const names = shown().map((e) => e.name);
      const found = matchFrom(names, next, sameAgain || next.length === 1 ? at() + 1 : at());
      setTyped(next);
      if (found >= 0) go(found);
      clearTimeout(typedTimer);
      typedTimer = setTimeout(() => setTyped(''), TYPE_AHEAD_MS);
    } else return;
    ev.preventDefault();
  };

  const canChoose = () => (mode() === 'folder' ? true : mode() === 'files' ? markedCount() > 0 : false);
  const chooseLabel = () =>
    mode() === 'folder' ? 'Choose this folder' : `Choose ${markedCount()} ${markedCount() === 1 ? 'file' : 'files'}`;

  const Tree = (tp: { places: Place[]; depth: number }) => (
    <For each={tp.places}>
      {(place) => {
        const Icon = placeIcon(place.kind, place.open);
        const here = () => place.path !== '%network' && samePath(place.path, folder());
        const leaf = place.kind === 'cdrom';
        return (
          <li role="treeitem" aria-expanded={leaf ? undefined : place.open} aria-selected={here()}>
            <div class={`fp-place${here() ? ' on' : ''}`} style={{ '--depth': String(tp.depth) }}>
              <button
                type="button"
                class="fp-twist"
                tabindex={-1}
                aria-label={place.open ? `Close ${place.label}` : `Open ${place.label}`}
                disabled={leaf}
                onClick={() => send('on-toggle', { path: place.path })}
              >
                <Show when={!leaf}>{place.open ? <ChevronDown size={14} /> : <ChevronRight size={14} />}</Show>
              </button>
              <button
                type="button"
                class={`fp-place-name kind-${place.kind}`}
                title={place.path === '%network' ? 'Network drives' : place.path}
                onClick={() =>
                  place.path === '%network' ? send('on-toggle', { path: place.path }) : send('on-go', { path: place.path })
                }
              >
                <Icon size={16} aria-hidden="true" />
                <span>{place.label}</span>
              </button>
            </div>
            <Show when={place.open && place.children.length > 0}>
              <ul role="group">
                <Tree places={place.children} depth={tp.depth + 1} />
              </ul>
            </Show>
          </li>
        );
      }}
    </For>
  );

  return (
    <section class="file-picker" style={typeof p().height === 'number' ? { height: `${p().height}px` } : undefined}>
      <div class="fp-head">
        <div class="panel-title">{str(p().title)}</div>
        <Show when={str(p().note)}>
          <div class="fp-note">{str(p().note)}</div>
        </Show>
      </div>
      <div class="fp-bar">
        <button type="button" class="button fp-icon" title="Up (Backspace)" aria-label="Up" disabled={p()['can-go-up'] === false} onClick={up}>
          <ArrowUp size={16} aria-hidden="true" />
        </button>
        <button type="button" class="button fp-icon" title="Home" aria-label="Home" onClick={() => send('on-home')}>
          <House size={16} aria-hidden="true" />
        </button>
        <form
          class="fp-path"
          onSubmit={(ev) => {
            ev.preventDefault();
            if (path().trim() !== '') send('on-go', { path: path().trim() });
          }}
        >
          <input
            type="text"
            aria-label="Folder or file"
            spellcheck={false}
            value={path()}
            onInput={(ev) => setPath(ev.currentTarget.value)}
          />
        </form>
        <input
          type="search"
          class="fp-filter"
          placeholder="Filter"
          aria-label="Filter names"
          value={filter()}
          onInput={(ev) => {
            setFilter(ev.currentTarget.value);
            setAt(0);
          }}
        />
      </div>
      <Show when={str(p().problem)}>
        <div class="fp-problem" role="alert">
          {str(p().problem)}
        </div>
      </Show>
      <div class="fp-body">
        <nav class="fp-places" aria-label="Places">
          <ul role="tree">
            <Tree places={placesOf(p().places)} depth={0} />
          </ul>
        </nav>
        <div
          class="fp-list"
          ref={list}
          role="listbox"
          tabindex={0}
          aria-label={`Contents of ${folder()}`}
          aria-multiselectable={mode() === 'files'}
          aria-activedescendant={shown().length > 0 ? rowId(at()) : undefined}
          onKeyDown={onKey}
        >
          <div class="fp-row fp-cols" aria-hidden="true">
            <span />
            <span>Name</span>
            <span class="fp-num">Changed</span>
            <span class="fp-num">Size</span>
          </div>
          <Show
            when={shown().length > 0}
            fallback={<div class="fp-empty">{filter() ? 'No names here hold that text.' : 'Nothing to choose in this folder.'}</div>}
          >
            <For each={shown()}>
              {(e, i) => {
                const Icon = e.folder ? Folder : fileIcon(e.name);
                return (
                  <div
                    id={rowId(i())}
                    role="option"
                    aria-selected={i() === at()}
                    class={`fp-row${e.folder ? ' folder' : ' file'}${i() === at() ? ' at' : ''}${marked().has(e.name) ? ' marked' : ''}`}
                    onClick={() => {
                      setAt(i());
                      list.focus({ preventScroll: true });
                    }}
                    onDblClick={() => open(i())}
                  >
                    <span class="fp-icon-cell">
                      <Icon size={16} aria-hidden="true" />
                    </span>
                    <span class="fp-name">{e.name}</span>
                    <span class="fp-num">{changedText(e.changed)}</span>
                    <span class="fp-num">{e.folder ? '' : sizeText(e.size)}</span>
                  </div>
                );
              }}
            </For>
          </Show>
        </div>
      </div>
      <div class="fp-foot">
        <Show when={typed()}>
          <span class="fp-typed" aria-live="polite">
            Finding “{typed()}”
          </span>
        </Show>
        <span class="fp-gap" />
        <Show when={mode() !== 'file'}>
          <button type="button" class="button primary" disabled={!canChoose()} onClick={() => send('on-choose')}>
            {chooseLabel()}
          </button>
        </Show>
        <button type="button" class="button" onClick={() => send('on-cancel')}>
          Cancel
        </button>
      </div>
    </section>
  );
}
