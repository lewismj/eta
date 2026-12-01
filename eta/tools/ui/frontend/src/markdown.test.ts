import { describe, expect, it } from 'vitest';
import { renderInline, renderMarkdown } from './markdown';

describe('renderInline', () => {
  it('formats bold, italic, code and links', () => {
    expect(renderInline('**CVA** is *expected* loss, see `cva`')).toBe(
      '<strong>CVA</strong> is <em>expected</em> loss, see <code>cva</code>',
    );
    expect(renderInline('[Eta](https://example.org/x)')).toBe(
      '<a href="https://example.org/x" target="_blank" rel="noopener noreferrer">Eta</a>',
    );
  });
  it('escapes HTML and drops unsafe links', () => {
    expect(renderInline('<script>x</script> & "q"')).toBe('&lt;script&gt;x&lt;/script&gt; &amp; &quot;q&quot;');
    expect(renderInline('[click](javascript:void)')).toBe('click');
  });
  it('does not format inside code spans', () => {
    expect(renderInline('`a*b*c` and $x$')).toContain('<code>a*b*c</code>');
  });
  it('maths needs tight dollars; prices stay text', () => {
    expect(renderInline('rate $\\lambda_0$ here')).toContain('data-tex="\\lambda_0"');
    expect(renderInline('costs $5 and $10 today')).toBe('costs $5 and $10 today');
    expect(renderInline('a $140.0 move')).toBe('a $140.0 move');
    expect(renderInline('literal \\$x\\$')).toBe('literal $x$');
  });
});

describe('renderMarkdown', () => {
  it('highlights eta fences and leaves other fences plain', () => {
    const eta = renderMarkdown('```eta\n(defun f (x) "<s>")\n```');
    expect(eta.startsWith('<pre class="code"><code>')).toBe(true);
    expect(eta).toContain('tok-');
    expect(eta).toContain('&lt;s&gt;');
    expect(renderMarkdown('```\n(a <b>)\n```')).toBe('<pre><code>(a &lt;b&gt;)</code></pre>');
  });

  it('headings start at h2 (the drawer title is the h1)', () => {
    expect(renderMarkdown('# Title\n## Sub')).toBe('<h2>Title</h2>\n<h3>Sub</h3>');
  });
  it('joins paragraph lines and separates on blank lines', () => {
    expect(renderMarkdown('one\ntwo\n\nthree')).toBe('<p>one two</p>\n<p>three</p>');
  });
  it('lists, with continuation lines', () => {
    expect(renderMarkdown('- a\n  more\n- b\n\n1. x\n2. y')).toBe(
      '<ul><li>a more</li><li>b</li></ul>\n<ol><li>x</li><li>y</li></ol>',
    );
  });
  it('tables', () => {
    expect(renderMarkdown('| A | B |\n|---|---|\n| 1 | **2** |')).toBe(
      '<table><thead><tr><th>A</th><th>B</th></tr></thead><tbody><tr><td>1</td><td><strong>2</strong></td></tr></tbody></table>',
    );
  });
  it('display maths on one line or several', () => {
    expect(renderMarkdown('$$a+b$$')).toContain('class="math math-display" data-tex="a+b" data-display="1"');
    expect(renderMarkdown('$$\na\n+b\n$$')).toContain('data-tex="a\n+b"');
  });
  it('fenced code is escaped verbatim', () => {
    expect(renderMarkdown('```\n<b>*x*</b>\n```')).toBe('<pre><code>&lt;b&gt;*x*&lt;/b&gt;</code></pre>');
  });
  it('block quotes and rules', () => {
    expect(renderMarkdown('> Try **this**\n\n---')).toBe('<blockquote><p>Try <strong>this</strong></p></blockquote>\n<hr>');
  });
});
