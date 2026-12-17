// @vitest-environment jsdom
import { beforeEach, describe, expect, it } from 'vitest';
import { newKey, openSessionKey } from './session';

describe('openSessionKey', () => {
  beforeEach(() => sessionStorage.clear());

  it('makes random keys in the form the server accepts', () => {
    expect(newKey()).toMatch(/^[0-9a-f]{32}$/);
    expect(newKey()).not.toBe(newKey());
  });

  it('keeps the key over a reload', () => {
    const page = new EventTarget();
    const first = openSessionKey(sessionStorage, page);
    page.dispatchEvent(new Event('pagehide'));
    expect(openSessionKey(sessionStorage, new EventTarget()).value).toBe(first.value);
  });

  it('gives a duplicated tab its own key', () => {
    const first = openSessionKey(sessionStorage, new EventTarget());
    // The duplicate starts with a copy of the storage while the first is open.
    expect(openSessionKey(sessionStorage, new EventTarget()).value).not.toBe(first.value);
  });

  it('starts again after the session has ended', () => {
    const page = new EventTarget();
    const first = openSessionKey(sessionStorage, page);
    first.forget();
    page.dispatchEvent(new Event('pagehide'));
    expect(openSessionKey(sessionStorage, new EventTarget()).value).not.toBe(first.value);
  });

  it('replaces a stored key of the wrong form', () => {
    sessionStorage.setItem('eta-ui-session', 'x&t=1');
    expect(openSessionKey(sessionStorage, new EventTarget()).value).toMatch(/^[0-9a-f]{32}$/);
  });

  it('works without storage', () => {
    expect(openSessionKey(null, new EventTarget()).value).toMatch(/^[0-9a-f]{32}$/);
  });
});
