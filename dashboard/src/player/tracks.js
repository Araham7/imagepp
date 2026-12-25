// The subtitles and chapters of the file a player shows (0.24.0). image.tracks comes with
// GET /api/v1/images/:id: [{id, kind, lang, label, default, updatedAt, ...}]. Subtitles start off; the
// CC button (or the c key) turns on the one the viewer picked last, else the file's default one.
import { useCallback, useEffect, useMemo, useState } from 'react';
import { parseVtt, readChapters } from './vtt.js';

const PREF = 'ipp.player.captions';  // "" = off, else a track id (remembered in this browser)

function pref() {
  try {
    const v = window.localStorage.getItem(PREF);
    return v === null ? null : JSON.parse(v);
  } catch {
    return null;
  }
}
function savePref(v) {
  try {
    window.localStorage.setItem(PREF, JSON.stringify(v));
  } catch {
    /* private mode */
  }
}

// a URL that changes when the track does (tracks are not part of a version)
function fresh(url, track) {
  return url + (url.includes('?') ? '&' : '?') + 'u=' + (track.updatedAt || 0);
}

export function trackLabel(t) {
  return t.label || t.lang || t.id;
}

/**
 * @param {object} image
 * @param {(tx: string) => Promise<string>} urlFor
 * @returns {{ subtitles: object[], active: string, setActive: (id: string) => void, toggle: () => string,
 *            cues: {start:number,end:number,text:string}[], chapters: {start:number,end:number,title:string}[] }}
 */
export function useMediaTracks(image, urlFor) {
  const list = useMemo(() => (Array.isArray(image.tracks) ? image.tracks : []), [image.tracks]);
  const subtitles = useMemo(() => list.filter((t) => t.kind !== 'chapters'), [list]);
  const chapterTrack = useMemo(() => list.find((t) => t.kind === 'chapters') || null, [list]);
  const [active, setActiveState] = useState(() => {
    const p = pref();
    return p && subtitles.some((t) => t.id === p) ? p : '';
  });
  const [cues, setCues] = useState([]);
  const [chapters, setChapters] = useState([]);

  const setActive = useCallback((id) => {
    setActiveState(id);
    savePref(id);
  }, []);

  // the c key / CC button: off <-> the last one picked (else the default one, else the first)
  const toggle = useCallback(() => {
    if (!subtitles.length) return '';
    if (active) {
      setActiveState('');
      savePref('');
      return '';
    }
    const p = pref();
    const pick = (p && subtitles.find((t) => t.id === p)) || subtitles.find((t) => t.default) || subtitles[0];
    setActiveState(pick.id);
    savePref(pick.id);
    return pick.id;
  }, [active, subtitles]);

  useEffect(() => {
    const t = subtitles.find((x) => x.id === active);
    setCues([]);
    if (!t) return undefined;
    const ctrl = new AbortController();
    (async () => {
      try {
        const url = await urlFor(`fl_subtitles:${t.id}`);
        const res = await fetch(fresh(url, t), { credentials: 'same-origin', signal: ctrl.signal });
        if (res.ok) setCues(parseVtt(await res.text()));
      } catch {
        /* no subtitles shown */
      }
    })();
    return () => ctrl.abort();
  }, [active, subtitles, urlFor]);

  useEffect(() => {
    setChapters([]);
    if (!chapterTrack) return undefined;
    const ctrl = new AbortController();
    (async () => {
      try {
        const url = await urlFor('fl_chapters,f_json');
        const res = await fetch(fresh(url, chapterTrack), { credentials: 'same-origin', signal: ctrl.signal });
        if (res.ok) setChapters(readChapters(await res.json()));
      } catch {
        /* no chapters shown */
      }
    })();
    return () => ctrl.abort();
  }, [chapterTrack, urlFor]);

  return { subtitles, active, setActive, toggle, cues, chapters };
}
