/**
 * Saving text from Eta to the user's machine (`ui:download`).
 *
 * The server sends `{type: 'download', text, filename, mime}`; the page
 * turns it into a Blob and clicks a temporary link, which the browser
 * treats as a download of that file name.
 */

/** The browser pieces a download needs; tests pass fakes. */
export interface DownloadEnv {
  createObjectURL(blob: Blob): string;
  revokeObjectURL(url: string): void;
  createAnchor(): {
    href: string;
    download: string;
    style: { display: string };
    click(): void;
    remove(): void;
  };
  attach(anchor: unknown): void;
  later(fn: () => void, ms: number): void;
}

const browserEnv = (): DownloadEnv => ({
  createObjectURL: (blob) => URL.createObjectURL(blob),
  revokeObjectURL: (url) => URL.revokeObjectURL(url),
  createAnchor: () => document.createElement('a'),
  attach: (anchor) => document.body.appendChild(anchor as Node),
  later: (fn, ms) => void setTimeout(fn, ms),
});

/**
 * A file name safe to offer: no folders, no control or reserved characters,
 * not empty. The browser may still adjust it.
 */
export function safeFilename(name: string, fallback = 'download.txt'): string {
  const base = name.split(/[\\/]/).pop() ?? '';
  // eslint-disable-next-line no-control-regex
  const cleaned = base.replace(/[\u0000-\u001f<>:"|?*]/g, '_').replace(/^[.\s]+|[.\s]+$/g, '');
  return cleaned.length > 0 ? cleaned.slice(0, 200) : fallback;
}

/** Offer `text` to the user as a file called `filename`. */
export function downloadText(
  text: string,
  filename: string,
  mime = 'text/plain',
  env: DownloadEnv = browserEnv(),
): string {
  const name = safeFilename(filename);
  const type = mime.length > 0 ? mime : 'text/plain';
  const url = env.createObjectURL(new Blob([text], { type: `${type};charset=utf-8` }));
  const anchor = env.createAnchor();
  anchor.href = url;
  anchor.download = name;
  anchor.style.display = 'none';
  env.attach(anchor);
  anchor.click();
  anchor.remove();
  // Revoking at once can cancel the download in some browsers.
  env.later(() => env.revokeObjectURL(url), 10_000);
  return name;
}
