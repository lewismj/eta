/**
 * Syntax colouring for Eta source in the info drawer's Code tab: a small
 * tokenizer that wraps comments, strings, numbers, constants, quoted
 * symbols, special forms, defined names and parentheses in classed spans
 * (coloured by theme tokens). Layout is left exactly as in the source.
 */

const SPECIAL = new Set([
  'module', 'import', 'export', 'begin', 'define', 'defun', 'defmacro', 'define-syntax', 'lambda',
  'let', 'let*', 'letrec', 'letrec*', 'if', 'cond', 'case', 'else', 'when', 'unless', 'and', 'or',
  'do', 'set!', 'quote', 'quasiquote', 'unquote', 'catch', 'raise', 'apply',
]);

const DEFINERS = new Set(['define', 'defun', 'defmacro', 'define-syntax']);

const NUMBER = /^[+-]?(\d+\.?\d*|\.\d+)([eE][+-]?\d+)?$/;
const DELIMITER = /[\s()"';]/;

export type TokenKind =
  | 'comment' | 'string' | 'number' | 'constant' | 'symbol' | 'special' | 'def' | 'paren' | 'plain';

export interface Token {
  kind: TokenKind;
  text: string;
}

/** Split Eta source into tokens; concatenating their text gives the input back. */
export function tokenizeEta(src: string): Token[] {
  const out: Token[] = [];
  let i = 0;
  // After `(define` or `(defun`, the next name is the one being defined,
  // including the `(define (name args)` form.
  let defineNext = false;
  let afterOpen = false;
  const push = (kind: TokenKind, text: string) => {
    const last = out[out.length - 1];
    if (last && last.kind === kind && kind === 'plain') last.text += text;
    else out.push({ kind, text });
  };

  while (i < src.length) {
    const c = src[i];
    if (c === ';') {
      const end = src.indexOf('\n', i);
      const j = end < 0 ? src.length : end;
      push('comment', src.slice(i, j));
      i = j;
      continue;
    }
    if (c === '"') {
      let j = i + 1;
      while (j < src.length && src[j] !== '"') j += src[j] === '\\' ? 2 : 1;
      j = Math.min(j + 1, src.length);
      push('string', src.slice(i, j));
      i = j;
      afterOpen = false;
      continue;
    }
    if (c === '(' || c === ')') {
      push('paren', c);
      i += 1;
      afterOpen = c === '(';
      continue;
    }
    if (/\s/.test(c)) {
      let j = i;
      while (j < src.length && /\s/.test(src[j])) j += 1;
      push('plain', src.slice(i, j));
      i = j;
      continue;
    }
    if (c === '#' && src[i + 1] === '\\') {
      // Character literal: #\x, #\( or a named one such as #\newline.
      let j = i + 3;
      while (j < src.length && !DELIMITER.test(src[j])) j += 1;
      push('constant', src.slice(i, j));
      i = j;
      afterOpen = false;
      continue;
    }
    if (c === "'" || c === '`' || c === ',') {
      // A quoted symbol is one token ('title); a quoted list keeps its parts.
      let j = i + 1;
      if (j < src.length && !DELIMITER.test(src[j])) {
        while (j < src.length && !DELIMITER.test(src[j])) j += 1;
        push('symbol', src.slice(i, j));
      } else {
        push('plain', c);
      }
      i = j;
      afterOpen = false;
      continue;
    }
    let j = i;
    while (j < src.length && !DELIMITER.test(src[j])) j += 1;
    const atom = src.slice(i, j);
    let kind: TokenKind = 'plain';
    if (defineNext) {
      kind = 'def';
      defineNext = false;
    } else if (NUMBER.test(atom)) {
      kind = 'number';
    } else if (atom === '#t' || atom === '#f') {
      kind = 'constant';
    } else if (afterOpen && SPECIAL.has(atom)) {
      kind = 'special';
      defineNext = DEFINERS.has(atom);
    }
    push(kind, atom);
    i = j;
    afterOpen = false;
  }
  return out;
}

const escapeHtml = (s: string) => s.replace(/&/g, '&amp;').replace(/</g, '&lt;').replace(/>/g, '&gt;');

/** Eta source as HTML: escaped text with each non-plain token in a `tok-<kind>` span. */
export function highlightEta(src: string): string {
  return tokenizeEta(src)
    .map((t) => (t.kind === 'plain' ? escapeHtml(t.text) : `<span class="tok-${t.kind}">${escapeHtml(t.text)}</span>`))
    .join('');
}
