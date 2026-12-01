/**
 * A small markdown renderer for panel help ('info): headings, paragraphs,
 * lists, tables, block quotes, rules, fenced code, inline code, bold,
 * italic, links and LaTeX maths. Everything is escaped; only http(s),
 * mailto and relative links are kept.
 *
 * Maths ($...$ inline, $$...$$ display) becomes placeholder elements that
 * typesetMath() fills with MathML via Temml, loaded on first use so it
 * costs nothing until someone opens a help panel. A dollar sign is maths
 * only when the opening $ is followed by a non-space and the closing $ is
 * preceded by a non-space and not followed by a digit, so prices such as
 * "$5 and $10" stay text; write \$ for a literal dollar.
 */

import { highlightEta } from './highlight';

const escapeHtml = (s: string): string =>
  s.replace(/&/g, '&amp;').replace(/</g, '&lt;').replace(/>/g, '&gt;').replace(/"/g, '&quot;');

const mathSpan = (tex: string, display: boolean): string =>
  `<span class="math${display ? ' math-display' : ''}" data-tex="${escapeHtml(tex)}" data-display="${display ? 1 : 0}">${escapeHtml(tex)}</span>`;

function safeHref(url: string): string | null {
  const u = url.trim();
  if (/^(https?:|mailto:)/i.test(u)) return u;
  if (/^[a-z][a-z0-9+.-]*:/i.test(u)) return null; // javascript:, data:, ...
  return u;
}

/** Inline formatting for one run of text. */
export function renderInline(src: string): string {
  const slots: string[] = [];
  const hold = (html: string) => `\u0000${slots.push(html) - 1}\u0000`;
  let s = src;
  // Code spans first: nothing inside them is formatted.
  s = s.replace(/`([^`]+)`/g, (_, code: string) => hold(`<code>${escapeHtml(code)}</code>`));
  s = s.replace(/\\\$/g, () => hold('$'));
  s = s.replace(/\$([^\s$](?:[^$]*[^\s$])?)\$(?!\d)/g, (_, tex: string) => hold(mathSpan(tex, false)));
  s = s.replace(/\[([^\]]+)\]\(([^)\s]+)\)/g, (_m, text: string, url: string) => {
    const href = safeHref(url);
    return href === null
      ? hold(escapeHtml(text))
      : hold(`<a href="${escapeHtml(href)}" target="_blank" rel="noopener noreferrer">${renderInline(text)}</a>`);
  });
  s = escapeHtml(s);
  s = s.replace(/\*\*([^*]+)\*\*/g, '<strong>$1</strong>');
  s = s.replace(/(^|[^*])\*([^*\s][^*]*?)\*(?!\*)/g, '$1<em>$2</em>');
  return s.replace(/\u0000(\d+)\u0000/g, (_, i: string) => slots[Number(i)]);
}

const cells = (line: string): string[] => {
  let t = line.trim();
  if (t.startsWith('|')) t = t.slice(1);
  if (t.endsWith('|')) t = t.slice(0, -1);
  return t.split('|').map((c) => c.trim());
};
const isTableRule = (line: string) => /^\s*\|?\s*:?-{3,}:?\s*(\|\s*:?-{3,}:?\s*)*\|?\s*$/.test(line);

/** Render markdown to an HTML string (maths left as placeholders). */
export function renderMarkdown(src: string): string {
  const lines = src.replace(/\r\n?/g, '\n').split('\n');
  const out: string[] = [];
  let para: string[] = [];
  const flush = () => {
    if (para.length) out.push(`<p>${renderInline(para.join(' '))}</p>`);
    para = [];
  };

  for (let i = 0; i < lines.length; i++) {
    const line = lines[i];
    const t = line.trim();

    if (t === '') {
      flush();
      continue;
    }
    if (t.startsWith('```')) {
      flush();
      const lang = t.slice(3).trim().toLowerCase();
      const body: string[] = [];
      while (++i < lines.length && !lines[i].trim().startsWith('```')) body.push(lines[i]);
      // Eta (and Scheme) blocks are highlighted as in the info drawer's Code tab.
      out.push(
        lang === 'eta' || lang === 'scheme'
          ? `<pre class="code"><code>${highlightEta(body.join('\n'))}</code></pre>`
          : `<pre><code>${escapeHtml(body.join('\n'))}</code></pre>`,
      );
      continue;
    }
    if (t.startsWith('$$')) {
      flush();
      let tex = t.slice(2);
      if (tex.endsWith('$$')) tex = tex.slice(0, -2);
      else {
        const body = [tex];
        while (++i < lines.length && !lines[i].trim().endsWith('$$')) body.push(lines[i]);
        if (i < lines.length) body.push(lines[i].trim().slice(0, -2));
        tex = body.join('\n');
      }
      out.push(`<div class="math-block">${mathSpan(tex.trim(), true)}</div>`);
      continue;
    }
    const h = /^(#{1,4})\s+(.*)$/.exec(t);
    if (h) {
      flush();
      const level = Math.min(4, h[1].length + 1); // # -> h2: the drawer title is the h1
      out.push(`<h${level}>${renderInline(h[2])}</h${level}>`);
      continue;
    }
    if (/^(-{3,}|\*{3,})$/.test(t)) {
      flush();
      out.push('<hr>');
      continue;
    }
    if (t.startsWith('|') && i + 1 < lines.length && isTableRule(lines[i + 1])) {
      flush();
      const head = cells(t);
      i++;
      const rows: string[][] = [];
      while (i + 1 < lines.length && lines[i + 1].trim().startsWith('|')) rows.push(cells(lines[++i]));
      out.push(
        `<table><thead><tr>${head.map((c) => `<th>${renderInline(c)}</th>`).join('')}</tr></thead><tbody>` +
          rows.map((r) => `<tr>${r.map((c) => `<td>${renderInline(c)}</td>`).join('')}</tr>`).join('') +
          '</tbody></table>',
      );
      continue;
    }
    if (t.startsWith('>')) {
      flush();
      const body: string[] = [t.replace(/^>\s?/, '')];
      while (i + 1 < lines.length && lines[i + 1].trim().startsWith('>')) body.push(lines[++i].trim().replace(/^>\s?/, ''));
      out.push(`<blockquote>${renderMarkdown(body.join('\n'))}</blockquote>`);
      continue;
    }
    const bullet = /^([-*]|\d+[.)])\s+/;
    if (bullet.test(t)) {
      flush();
      const ordered = /^\d/.test(t);
      const items: string[] = [];
      let cur: string[] = [t.replace(bullet, '')];
      while (i + 1 < lines.length) {
        const next = lines[i + 1];
        if (bullet.test(next.trim()) && /^\d/.test(next.trim()) === ordered && !/^\s{2,}/.test(next)) {
          items.push(cur.join(' '));
          cur = [next.trim().replace(bullet, '')];
          i++;
        } else if (next.trim() !== '' && /^\s+/.test(next)) {
          cur.push(next.trim()); // continuation line
          i++;
        } else break;
      }
      items.push(cur.join(' '));
      const tag = ordered ? 'ol' : 'ul';
      out.push(`<${tag}>${items.map((it) => `<li>${renderInline(it)}</li>`).join('')}</${tag}>`);
      continue;
    }
    para.push(t);
  }
  flush();
  return out.join('\n');
}

type Temml = typeof import('temml').default;
let temmlLoad: Promise<Temml> | null = null;

/** Temml and its stylesheet, fetched on first use. */
function loadTemml(): Promise<Temml> {
  temmlLoad ??= Promise.all([import('temml'), import('temml/dist/Temml-Local.css')]).then(([m]) => m.default);
  return temmlLoad;
}

/** Replace every maths placeholder under `root` with MathML. */
export async function typesetMath(root: HTMLElement): Promise<void> {
  const spans = Array.from(root.querySelectorAll<HTMLElement>('.math[data-tex]'));
  if (spans.length === 0) return;
  const temml = await loadTemml();
  for (const el of spans) {
    if (!el.isConnected) continue;
    try {
      temml.render(el.dataset.tex ?? '', el, { displayMode: el.dataset.display === '1', throwOnError: false });
      el.removeAttribute('data-tex');
    } catch {
      el.classList.add('math-error'); // leave the TeX source visible
    }
  }
}
