import type { JSX } from 'solid-js';

/** Common sizing props: 'width (px), 'flex (grow factor), 'height (px). */
export function boxStyle(p: Record<string, unknown>): JSX.CSSProperties {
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
