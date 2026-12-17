/**
 * This tab's session key, for apps that give each tab its own state
 * (ui:serve). A reload must find the same session, and a duplicated tab must
 * not. Browsers copy sessionStorage to a duplicate, so the key is there only
 * while no page is using it: taken out on load, and put back when the page
 * goes away.
 */

const STORAGE_KEY = 'eta-ui-session';

export interface SessionKey {
  readonly value: string;
  /** The session has ended: the next page in this tab gets a new one. */
  forget(): void;
}

/** 32 hex digits. Anyone with the key can open the session, so it is random. */
export function newKey(): string {
  const bytes = crypto.getRandomValues(new Uint8Array(16));
  return Array.from(bytes, (b) => b.toString(16).padStart(2, '0')).join('');
}

/** `storage` is null where the browser does not allow it, as in some frames. */
export function openSessionKey(storage: Storage | null, page: EventTarget): SessionKey {
  const take = (): string | null => {
    try {
      const key = storage?.getItem(STORAGE_KEY) ?? null;
      storage?.removeItem(STORAGE_KEY);
      return key;
    } catch {
      return null;
    }
  };

  const stored = take();
  const value = stored && /^[0-9a-f]{32}$/.test(stored) ? stored : newKey();
  let kept = true;

  page.addEventListener('pagehide', () => {
    if (!kept) return;
    try {
      storage?.setItem(STORAGE_KEY, value);
    } catch {
      // Without storage a reload starts a new session.
    }
  });
  // Back from the browser's page cache: this page is in use again.
  page.addEventListener('pageshow', (ev) => {
    if ((ev as PageTransitionEvent).persisted) take();
  });

  return {
    value,
    forget: () => {
      kept = false;
    },
  };
}

function tabStorage(): Storage | null {
  try {
    return window.sessionStorage;
  } catch {
    return null;
  }
}

export const sessionKey: SessionKey = openSessionKey(tabStorage(), window);
