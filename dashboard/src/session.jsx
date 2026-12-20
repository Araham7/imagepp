import { createContext, useCallback, useContext, useEffect, useRef, useState } from 'react';
import { api, get, setCsrf, setLoggedOutHandler } from './api.js';

const SessionContext = createContext(null);

export function SessionProvider({ children }) {
  const [state, setState] = useState({ loading: true, me: null, system: null, message: '' });

  const loadSystem = useCallback(async () => {
    try {
      return await get('/system');
    } catch {
      return null;
    }
  }, []);

  const accept = useCallback(
    async (session) => {
      setCsrf(session.csrfToken);
      const system = await loadSystem();
      setState({ loading: false, me: session.app, system, expiresAt: session.expiresAt, message: '' });
    },
    [loadSystem],
  );

  useEffect(() => {
    setLoggedOutHandler((message) => {
      setCsrf('');
      setState((s) => (s.me ? { loading: false, me: null, system: null, message: message || 'Your session has ended.' } : s));
    });
    get('/session')
      .then(accept)
      .catch(() => setState({ loading: false, me: null, system: null, message: '' }));
  }, [accept]);

  const login = useCallback(
    async (key) => {
      const s = await api('POST', '/session', { body: { key } });
      await accept(s);
    },
    [accept],
  );

  const logout = useCallback(async () => {
    try {
      await api('DELETE', '/session');
    } catch {
      // the cookie is gone either way
    }
    setCsrf('');
    setState({ loading: false, me: null, system: null, message: 'Logged out.' });
  }, []);

  const can = useCallback(
    (perm) => {
      const p = state.me ? state.me.permissions : [];
      if (p.includes('admin')) return true;
      if (perm === 'read') return p.includes('read') || p.includes('write');
      return p.includes(perm);
    },
    [state.me],
  );

  return <SessionContext.Provider value={{ ...state, login, logout, can }}>{children}</SessionContext.Provider>;
}

export function useSession() {
  return useContext(SessionContext);
}

// ---- live events (GET /api/v1/events, Server-Sent Events)
const EventsContext = createContext(null);

const EVENT_TYPES = [
  'image.uploaded', 'image.updated', 'image.deleted', 'image.restored', 'image.purged', 'image.version_created',
  'moderation.pending', 'moderation.approved', 'moderation.rejected', 'webhook.delivered', 'webhook.failed', 'resync',
];

export function EventsProvider({ children }) {
  const { me } = useSession();
  const listeners = useRef(new Set());
  const [connected, setConnected] = useState(false);
  const [recent, setRecent] = useState([]);

  useEffect(() => {
    if (!me || typeof EventSource === 'undefined') return undefined;
    const es = new EventSource('/api/v1/events');
    // the server holds each request until there is news, so 'open' can come late: connecting counts as on
    setConnected(true);
    // every answer ends the connection and the browser reconnects at once: only CLOSED is "off"
    es.onopen = () => setConnected(true);
    es.onerror = () => setConnected(es.readyState !== EventSource.CLOSED);
    const handle = (type) => (ev) => {
      let data = {};
      try {
        data = JSON.parse(ev.data || '{}');
      } catch {
        data = {};
      }
      const e = { type, data, id: ev.lastEventId, at: Date.now() };
      if (type !== 'resync') setRecent((r) => [e, ...r].slice(0, 30));
      for (const fn of listeners.current) fn(e);
    };
    for (const t of EVENT_TYPES) es.addEventListener(t, handle(t));
    return () => {
      es.close();
      setConnected(false);
    };
  }, [me]);

  const subscribe = useCallback((fn) => {
    listeners.current.add(fn);
    return () => listeners.current.delete(fn);
  }, []);

  return <EventsContext.Provider value={{ subscribe, connected, recent }}>{children}</EventsContext.Provider>;
}

export function useEvents() {
  return useContext(EventsContext);
}

// call `fn` when an event whose type starts with one of `prefixes` arrives (debounced)
export function useLiveRefresh(prefixes, fn, delay = 400) {
  const { subscribe } = useEvents();
  const fnRef = useRef(fn);
  fnRef.current = fn;
  const key = prefixes.join('|');
  useEffect(() => {
    let t = null;
    const list = key.split('|');
    const off = subscribe((e) => {
      if (e.type !== 'resync' && !list.some((p) => e.type.startsWith(p))) return;
      clearTimeout(t);
      t = setTimeout(() => fnRef.current(e), delay);
    });
    return () => {
      off();
      clearTimeout(t);
    };
  }, [subscribe, key, delay]);
}
