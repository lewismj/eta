import { describe, expect, it } from 'vitest';
import { highlightEta, tokenizeEta } from './highlight';

const kinds = (src: string) => tokenizeEta(src).filter((t) => t.kind !== 'plain').map((t) => [t.kind, t.text]);

describe('tokenizeEta', () => {
  it('round-trips the source exactly', () => {
    const src = ';; c\n(defun f (x)\n  (list "a(b" #\\( #\\newline \'k 1.5e3 #t))\n';
    expect(tokenizeEta(src).map((t) => t.text).join('')).toBe(src);
  });

  it('marks the defined name for defun, define and (define (name ...))', () => {
    expect(kinds('(defun f (x) x)')).toContainEqual(['def', 'f']);
    expect(kinds('(define n 3)')).toContainEqual(['def', 'n']);
    expect(kinds('(define (g y) y)')).toContainEqual(['def', 'g']);
  });

  it('colours special forms only in call position', () => {
    expect(kinds('(let ((x 1)) x)')).toContainEqual(['special', 'let']);
    expect(kinds('(f if)')).not.toContainEqual(['special', 'if']);
  });

  it('keeps parens inside strings, chars and comments out of the paren tokens', () => {
    const t = kinds('(f ")(" #\\) ; )\n)');
    expect(t).toEqual([
      ['paren', '('],
      ['string', '")("'],
      ['constant', '#\\)'],
      ['comment', '; )'],
      ['paren', ')'],
    ]);
  });

  it('numbers, constants and quoted symbols', () => {
    expect(kinds("(g -2 0.5 #f 'title)")).toEqual([
      ['paren', '('],
      ['number', '-2'],
      ['number', '0.5'],
      ['constant', '#f'],
      ['symbol', "'title"],
      ['paren', ')'],
    ]);
  });
});

describe('highlightEta', () => {
  it('escapes HTML and wraps tokens in spans', () => {
    expect(highlightEta('(< a "<b>")')).toBe(
      '<span class="tok-paren">(</span>&lt; a <span class="tok-string">"&lt;b&gt;"</span><span class="tok-paren">)</span>',
    );
  });
});
