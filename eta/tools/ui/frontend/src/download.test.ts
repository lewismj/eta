import { describe, expect, it } from 'vitest';
import { DownloadEnv, downloadText, safeFilename } from './download';

describe('safeFilename', () => {
  it('keeps ordinary names', () => {
    expect(safeFilename('value-premium.json')).toBe('value-premium.json');
  });

  it('drops folders and reserved characters', () => {
    expect(safeFilename('../../etc/passwd')).toBe('passwd');
    expect(safeFilename('C:\\Users\\x\\report.md')).toBe('report.md');
    expect(safeFilename('a<b>c:d"e|f?g*h.txt')).toBe('a_b_c_d_e_f_g_h.txt');
    expect(safeFilename('line\nbreak.txt')).toBe('line_break.txt');
  });

  it('falls back when nothing is left', () => {
    expect(safeFilename('')).toBe('download.txt');
    expect(safeFilename('...')).toBe('download.txt');
    expect(safeFilename('dir/')).toBe('download.txt');
  });
});

describe('downloadText', () => {
  function fakeEnv() {
    const log: string[] = [];
    const blobs: Blob[] = [];
    const pending: (() => void)[] = [];
    const anchor = {
      href: '',
      download: '',
      style: { display: '' },
      click: () => log.push(`click ${anchor.download} ${anchor.href}`),
      remove: () => log.push('remove'),
    };
    const env: DownloadEnv = {
      createObjectURL: (blob) => {
        blobs.push(blob);
        return 'blob:1';
      },
      revokeObjectURL: (url) => log.push(`revoke ${url}`),
      createAnchor: () => anchor,
      attach: () => log.push('attach'),
      later: (fn) => pending.push(fn),
    };
    return { env, log, blobs, pending, anchor };
  }

  it('clicks a hidden link to a blob with the text, then revokes it later', async () => {
    const { env, log, blobs, pending, anchor } = fakeEnv();
    const name = downloadText('{"a":1}', 'project.json', 'application/json', env);
    expect(name).toBe('project.json');
    expect(log).toEqual(['attach', 'click project.json blob:1', 'remove']);
    expect(anchor.style.display).toBe('none');
    expect(blobs[0].type).toBe('application/json;charset=utf-8');
    expect(await blobs[0].text()).toBe('{"a":1}');
    pending.forEach((fn) => fn());
    expect(log.at(-1)).toBe('revoke blob:1');
  });

  it('defaults the type and cleans the name', () => {
    const { env, blobs, anchor } = fakeEnv();
    downloadText('x', '../notes.md', '', env);
    expect(anchor.download).toBe('notes.md');
    expect(blobs[0].type).toBe('text/plain;charset=utf-8');
  });
});
