// The dashboard's video player: one <video> with our own controls.
//
//  - quality: Original (no waiting), 360p … 1080p (MP4 made by the server), Auto (adaptive HLS:
//    Safari plays it itself, other browsers through hls.js, loaded only when picked)
//  - the server may still be making a version (202 Processing): the player waits, then plays it,
//    keeping the time and play / pause
//  - timeline with what is buffered, a preview picture while hovering / dragging (one sheet of
//    timeline pictures from the server, fl_sprite + its WebVTT; single frames as a fallback), ±10 s, speed,
//    volume, loop, picture-in-picture, fullscreen, a still of the current frame
//  - keys: space / k play, ← → 5 s, j l 10 s, ↑ ↓ volume, m mute, f fullscreen, p picture in picture,
//    , . one frame (paused), 0-9 jump to 0-90 %, ? the key list; phones: double tap the sides ±10 s
//  - subtitles (0.24.0: fl_subtitles:<track>, drawn by the player, the same in full screen) with a menu,
//    chapters (fl_chapters,f_json) as marks on the timeline, their names while hovering and a list to jump;
//    key c turns subtitles on / off
//  - volume, mute and speed are remembered; the position of each video for this browser session
import { useCallback, useEffect, useMemo, useRef, useState } from 'react';
import {
  AlertTriangle, Camera, Captions, Check, Gauge, ListOrdered, Loader2, Maximize, Minimize, Pause, PictureInPicture2, Play, Redo2, Repeat, RotateCcw,
  Settings2, Undo2, Volume1, Volume2, VolumeX,
} from 'lucide-react';
import { cueAt, cueStyle, parseSpriteVtt } from './sprite.js';
import { trackLabel, useMediaTracks } from './tracks.js';
import { activeCues, chapterAt } from './vtt.js';

const SPEEDS = [0.25, 0.5, 0.75, 1, 1.25, 1.5, 1.75, 2];
const LADDER = [360, 480, 720, 1080, 1440, 2160];

export function clock(sec) {
  if (!Number.isFinite(sec) || sec < 0) sec = 0;
  const t = Math.floor(sec);
  const h = Math.floor(t / 3600);
  const m = Math.floor((t % 3600) / 60);
  const s = String(t % 60).padStart(2, '0');
  return h ? `${h}:${String(m).padStart(2, '0')}:${s}` : `${m}:${s}`;
}

const store = {
  get(k, d) {
    try {
      const v = window.localStorage.getItem('ipp.player.' + k);
      return v === null ? d : JSON.parse(v);
    } catch {
      return d;
    }
  },
  set(k, v) {
    try {
      window.localStorage.setItem('ipp.player.' + k, JSON.stringify(v));
    } catch {
      /* private mode */
    }
  },
};

function positionKey(id, version) {
  return `ipp.pos.${id}.v${version}`;
}

/**
 * @param {object} props
 * @param {object} props.image the image record (id, version, width, height, duration, media)
 * @param {(transformation: string) => Promise<string>} props.urlFor a URL for a transformation ("" = the
 *   original); signed by the page when the image needs it
 * @param {string} [props.poster]
 */
export default function VideoPlayer({ image, urlFor, poster }) {
  const wrap = useRef(null);
  const video = useRef(null);
  const hlsRef = useRef(null);
  const hideTimer = useRef(0);
  const lastTap = useRef({ t: 0, x: 0 });
  const [quality, setQuality] = useState('original');
  const [src, setSrc] = useState('');
  const [preparing, setPreparing] = useState('');  // a message while the server makes this version
  const [error, setError] = useState('');
  const [attempt, setAttempt] = useState(0);
  const [playing, setPlaying] = useState(false);
  const [waiting, setWaiting] = useState(false);
  const [time, setTime] = useState(0);
  const [duration, setDuration] = useState((image.duration || 0) / 1000);
  const [buffered, setBuffered] = useState([]);
  const [volume, setVolume] = useState(() => store.get('volume', 1));
  const [muted, setMuted] = useState(() => store.get('muted', false));
  const [speed, setSpeed] = useState(() => store.get('speed', 1));
  const [loop, setLoop] = useState(false);
  const [menu, setMenu] = useState('');  // '' | 'quality' | 'speed' | 'captions' | 'chapters' | 'help'
  const [controls, setControls] = useState(true);
  const [fullscreen, setFullscreen] = useState(false);
  const [hover, setHover] = useState(null);  // { x, time, url, cue }
  const [sprite, setSprite] = useState(null);  // the timeline pictures, once the sheet is there
  const [scrubbing, setScrubbing] = useState(false);
  const [flash, setFlash] = useState('');  // a short note in the middle (+10 s, 1.5×, …)
  const resume = useRef({ time: 0, play: false });
  const tracks = useMediaTracks(image, urlFor);  // 0.24.0: subtitles + chapters
  const chapters = tracks.chapters;

  const height = image.height || 0;
  const qualities = useMemo(() => {
    const list = [{ key: 'original', label: 'Original', sub: height ? `${height}p` : '' }];
    for (const h of LADDER) if (!height || h < height) list.push({ key: String(h), label: `${h}p`, sub: 'MP4' });
    list.push({ key: 'auto', label: 'Auto', sub: 'adaptive (HLS)' });
    return list;
  }, [height]);

  const say = useCallback((text) => {
    setFlash(text);
    window.clearTimeout(say.t);
    say.t = window.setTimeout(() => setFlash(''), 700);
  }, []);

  // ---- choose / load a source
  const destroyHls = () => {
    if (hlsRef.current) {
      hlsRef.current.destroy();
      hlsRef.current = null;
    }
  };

  // the server answers 202 while it makes a version: ask again until it is there
  const ready = useCallback(async (url, label, signal) => {
    for (let i = 0; i < 400; i++) {
      if (signal.aborted) return false;
      let res;
      try {
        res = await fetch(url, { method: 'GET', headers: { Range: 'bytes=0-0' }, credentials: 'same-origin', signal });
      } catch (e) {
        if (signal.aborted) return false;
        throw new Error('The server can not be reached');
      }
      if (res.status !== 202) {
        if (!res.ok && res.status !== 206) {
          let msg = `The server answered ${res.status}`;
          try {
            msg = (await res.json()).error || msg;
          } catch {
            /* not JSON */
          }
          throw new Error(msg);
        }
        return true;
      }
      setPreparing(`Making the ${label} version on the server…`);
      await new Promise((r) => setTimeout(r, 1500));
    }
    throw new Error('The server is taking too long');
  }, []);

  useEffect(() => {
    const ctrl = new AbortController();
    let off = false;
    (async () => {
      setError('');
      setPreparing('');
      destroyHls();
      const q = qualities.find((x) => x.key === quality) || qualities[0];
      try {
        const tx = quality === 'original' ? '' : quality === 'auto' ? 'sp_hls' : `h_${quality},c_limit,f_mp4`;
        const url = await urlFor(tx);
        if (off) return;
        if (!(await ready(url, q.label, ctrl.signal)) || off) return;
        setPreparing('');
        const v = video.current;
        if (quality === 'auto' && !v.canPlayType('application/vnd.apple.mpegurl')) {
          const { default: Hls } = await import('hls.js/dist/hls.light.mjs');
          if (off) return;
          if (!Hls.isSupported()) throw new Error('This browser can not play adaptive video; pick a size');
          const hls = new Hls({ enableWorker: true, capLevelToPlayerSize: true });
          hlsRef.current = hls;
          hls.on(Hls.Events.ERROR, (_, data) => {
            if (data.fatal) setError('The stream stopped: ' + (data.details || 'error'));
          });
          hls.loadSource(url);
          hls.attachMedia(v);
          setSrc('hls:' + url);
        } else {
          setSrc(url);
        }
      } catch (e) {
        if (!off) {
          setPreparing('');
          setError(e.message || String(e));
        }
      }
    })();
    return () => {
      off = true;
      ctrl.abort();
    };
  }, [quality, attempt, image.id, image.version]); // eslint-disable-line react-hooks/exhaustive-deps

  useEffect(() => () => destroyHls(), []);

  // when a new source is ready: go back to the same time, keep playing if it was
  const onLoaded = () => {
    const v = video.current;
    setDuration(v.duration || (image.duration || 0) / 1000);
    let at = resume.current.time;
    if (!at) {
      try {
        at = Number(window.sessionStorage.getItem(positionKey(image.id, image.version))) || 0;
      } catch {
        at = 0;
      }
      if (at > (v.duration || 0) - 2) at = 0;
    }
    if (at) v.currentTime = at;
    v.playbackRate = speed;
    if (resume.current.play) v.play().catch(() => {});
    resume.current = { time: 0, play: false };
  };

  const pickQuality = (key) => {
    const v = video.current;
    resume.current = { time: v ? v.currentTime : 0, play: v ? !v.paused : false };
    setMenu('');
    if (key !== quality) setQuality(key);
  };

  // ---- media state
  useEffect(() => {
    const v = video.current;
    if (!v) return;
    v.volume = volume;
    v.muted = muted;
    store.set('volume', volume);
    store.set('muted', muted);
  }, [volume, muted]);
  useEffect(() => {
    if (video.current) video.current.playbackRate = speed;
    store.set('speed', speed);
  }, [speed]);
  useEffect(() => {
    if (video.current) video.current.loop = loop;
  }, [loop]);

  const updateBuffered = () => {
    const v = video.current;
    const out = [];
    for (let i = 0; i < v.buffered.length; i++) out.push([v.buffered.start(i), v.buffered.end(i)]);
    setBuffered(out);
  };

  const onTime = () => {
    const v = video.current;
    if (!scrubbing) setTime(v.currentTime);
    try {
      window.sessionStorage.setItem(positionKey(image.id, image.version), String(Math.floor(v.currentTime)));
    } catch {
      /* ignore */
    }
  };

  // ---- actions
  const toggle = useCallback(() => {
    const v = video.current;
    if (!v || !src) return;
    if (v.paused || v.ended) v.play().catch((e) => setError(e.message));
    else v.pause();
  }, [src]);

  const seekBy = useCallback(
    (d) => {
      const v = video.current;
      if (!v) return;
      v.currentTime = Math.max(0, Math.min((v.duration || duration) - 0.05, v.currentTime + d));
      setTime(v.currentTime);
      say(`${d > 0 ? '+' : '−'}${Math.abs(d)} s`);
    },
    [duration, say],
  );

  const setVol = (x) => {
    const n = Math.max(0, Math.min(1, x));
    setVolume(n);
    if (n > 0) setMuted(false);
  };

  const fullscreenToggle = useCallback(async () => {
    const el = wrap.current;
    try {
      if (document.fullscreenElement) await document.exitFullscreen();
      else if (el.requestFullscreen) await el.requestFullscreen();
      else if (video.current.webkitEnterFullscreen) video.current.webkitEnterFullscreen();  // iPhone
    } catch {
      /* not allowed */
    }
  }, []);
  useEffect(() => {
    const on = () => setFullscreen(!!document.fullscreenElement);
    document.addEventListener('fullscreenchange', on);
    return () => document.removeEventListener('fullscreenchange', on);
  }, []);

  const pip = useCallback(async () => {
    const v = video.current;
    try {
      if (document.pictureInPictureElement) await document.exitPictureInPicture();
      else if (v.requestPictureInPicture) await v.requestPictureInPicture();
    } catch {
      say('Picture in picture is not available');
    }
  }, [say]);

  // a video from another address (CDN_URL) can't be read from a canvas: then the server makes the
  // still (so_<time>,f_png) and it opens in a new tab
  const serverStill = async (t, name) => {
    try {
      const url = await urlFor(`so_${Number(t.toFixed(2))},f_png`);
      const a = document.createElement('a');
      a.href = url;
      a.target = '_blank';
      a.rel = 'noopener';
      a.download = name;
      a.click();
      say('Still opened in a new tab');
    } catch {
      say('This still cannot be saved');
    }
  };

  const snapshot = () => {
    const v = video.current;
    if (!v || !v.videoWidth) return;
    const t = v.currentTime;
    const name = `${image.id}-${clock(t).replace(/:/g, '-')}.png`;
    const c = document.createElement('canvas');
    c.width = v.videoWidth;
    c.height = v.videoHeight;
    try {
      c.getContext('2d').drawImage(v, 0, 0);
      c.toBlob((b) => {
        if (!b) return serverStill(t, name);
        const a = document.createElement('a');
        a.href = URL.createObjectURL(b);
        a.download = name;
        a.click();
        setTimeout(() => URL.revokeObjectURL(a.href), 1000);
        say('Still saved');
      }, 'image/png');
    } catch {
      serverStill(t, name);  // SecurityError: the canvas is "tainted" by a cross-origin video
    }
  };

  // ---- controls show / hide
  const poke = useCallback(() => {
    setControls(true);
    window.clearTimeout(hideTimer.current);
    hideTimer.current = window.setTimeout(() => {
      if (video.current && !video.current.paused) {
        setControls(false);
        setMenu('');
      }
    }, 2500);
  }, []);
  useEffect(() => () => window.clearTimeout(hideTimer.current), []);

  // ---- keyboard (when the player has the focus)
  const onKey = (e) => {
    const v = video.current;
    if (!v || e.altKey || e.ctrlKey || e.metaKey) return;
    const k = e.key;
    let done = true;
    if (k === ' ' || k === 'k') toggle();
    else if (k === 'ArrowLeft') seekBy(-5);
    else if (k === 'ArrowRight') seekBy(5);
    else if (k === 'j') seekBy(-10);
    else if (k === 'l') seekBy(10);
    else if (k === 'ArrowUp') {
      setVol(volume + 0.1);
      say(`Volume ${Math.round(Math.min(1, volume + 0.1) * 100)}%`);
    } else if (k === 'ArrowDown') {
      setVol(volume - 0.1);
      say(`Volume ${Math.round(Math.max(0, volume - 0.1) * 100)}%`);
    } else if (k === 'm') setMuted((x) => !x);
    else if (k === 'f') fullscreenToggle();
    else if (k === 'p') pip();
    else if (k === 'c' && tracks.subtitles.length) {
      const on = tracks.toggle();
      const t = tracks.subtitles.find((x) => x.id === on);
      say(t ? `Subtitles: ${trackLabel(t)}` : 'Subtitles off');
    }
    else if ((k === ',' || k === '.') && v.paused) {
      const fps = (image.media && image.media.fps) || 25;
      v.currentTime = Math.max(0, v.currentTime + (k === '.' ? 1 : -1) / fps);
      setTime(v.currentTime);
    } else if (/^[0-9]$/.test(k)) {
      v.currentTime = ((v.duration || duration) * Number(k)) / 10;
      setTime(v.currentTime);
    } else if (k === '<' || k === '>') {
      const i = SPEEDS.indexOf(speed);
      const n = SPEEDS[Math.max(0, Math.min(SPEEDS.length - 1, i + (k === '>' ? 1 : -1)))];
      setSpeed(n);
      say(`${n}×`);
    } else if (k === '?') setMenu((m) => (m === 'help' ? '' : 'help'));
    else if (k === 'Escape') setMenu('');
    else done = false;
    if (done) {
      e.preventDefault();
      poke();
    }
  };

  // ---- timeline pictures: one sheet (fl_sprite) + its WebVTT, loaded quietly in the background
  useEffect(() => {
    const ctrl = new AbortController();
    let off = false;
    setSprite(null);
    (async () => {
      try {
        const vttUrl = await urlFor('fl_sprite,f_vtt');
        if (off) return;
        const res = await fetch(vttUrl, { credentials: 'same-origin', signal: ctrl.signal });
        if (!res.ok) return;
        const s = parseSpriteVtt(await res.text(), new URL(vttUrl, window.location.href).href);
        if (!s || off) return;
        for (let i = 0; i < 80 && !off; i++) {  // the server may still be making the sheet (202)
          const r = await fetch(s.url, { credentials: 'same-origin', signal: ctrl.signal });
          if (r.status === 200) {
            await r.blob();  // in the browser's cache now
            if (!off) setSprite(s);
            return;
          }
          if (r.status !== 202) return;
          await new Promise((done) => setTimeout(done, 1500));
        }
      } catch {
        /* no sheet: single frames stay the preview */
      }
    })();
    return () => {
      off = true;
      ctrl.abort();
    };
  }, [urlFor, image.id, image.version]);

  // ---- timeline: hover preview + drag
  const bar = useRef(null);
  const previewFor = useRef({ t: -1, url: '' });
  const timeAt = (clientX) => {
    const r = bar.current.getBoundingClientRect();
    const f = Math.max(0, Math.min(1, (clientX - r.left) / r.width));
    return { f, t: f * (duration || 0), x: clientX - r.left, w: r.width };
  };
  const preview = useCallback(
    async (t) => {
      const step = duration > 600 ? 10 : 2;  // round, so nearby positions share one picture (cached)
      const at = Math.min(Math.max(0, duration - 0.1), Math.round(t / step) * step);
      if (previewFor.current.t === at) return previewFor.current.url;
      previewFor.current = { t: at, url: '' };
      const url = await urlFor(`so_${Number(at.toFixed(1))},w_192,f_jpg`);
      if (previewFor.current.t === at) previewFor.current.url = url;
      return url;
    },
    [duration, urlFor],
  );
  const onBarMove = async (e) => {
    if (!duration) return;
    const { t, x, w } = timeAt(e.clientX);
    if (sprite) {  // the sheet is here: the picture for this time at once, no request
      setHover({ x: Math.max(60, Math.min(w - 60, x)), time: t, url: '', cue: cueAt(sprite, t) });
      if (scrubbing) setTime(t);
      return;
    }
    const h = { x: Math.max(60, Math.min(w - 60, x)), time: t, url: previewFor.current.url };
    setHover(h);
    if (scrubbing) setTime(t);
    window.clearTimeout(onBarMove.t);
    onBarMove.t = window.setTimeout(async () => {
      const url = await preview(t);
      setHover((cur) => (cur ? { ...cur, url } : cur));
    }, 120);
  };
  const onBarDown = (e) => {
    if (!duration) return;
    e.currentTarget.setPointerCapture(e.pointerId);
    setScrubbing(true);
    const { t } = timeAt(e.clientX);
    setTime(t);
  };
  const onBarUp = (e) => {
    if (!scrubbing) return;
    setScrubbing(false);
    const { t } = timeAt(e.clientX);
    video.current.currentTime = t;
    setTime(t);
    if (e.pointerType !== 'mouse') setHover(null);
  };
  const onBarKey = (e) => {
    if (e.key === 'ArrowLeft' || e.key === 'ArrowRight') {
      e.stopPropagation();
      e.preventDefault();
      seekBy(e.key === 'ArrowRight' ? 5 : -5);
    }
  };

  // phones: a double tap on the left / right third jumps 10 s, a single tap shows the controls
  const onSurfaceClick = (e) => {
    const r = wrap.current.getBoundingClientRect();
    const x = e.clientX - r.left;
    const now = Date.now();
    const touch = e.nativeEvent.pointerType === 'touch' || window.matchMedia('(pointer: coarse)').matches;
    if (touch) {
      if (now - lastTap.current.t < 300 && Math.abs(lastTap.current.x - x) < 80) {
        if (x < r.width / 3) seekBy(-10);
        else if (x > (2 * r.width) / 3) seekBy(10);
        else fullscreenToggle();
        lastTap.current = { t: 0, x: 0 };
        return;
      }
      lastTap.current = { t: now, x };
      if (!controls) poke();
      else if (x > r.width / 3 && x < (2 * r.width) / 3) toggle();
      else poke();
      return;
    }
    toggle();
    poke();
  };

  const progress = duration ? (time / duration) * 100 : 0;
  const lines = activeCues(tracks.cues, time);
  const chapter = chapterAt(chapters, time);
  const hoverChapter = hover ? chapterAt(chapters, hover.time) : null;
  const VolIcon = muted || volume === 0 ? VolumeX : volume < 0.5 ? Volume1 : Volume2;
  const show = controls || !playing || !!menu || scrubbing;
  const qLabel = (qualities.find((x) => x.key === quality) || {}).label;

  return (
    <div
      ref={wrap}
      className={'vp' + (show ? ' vp-show' : '') + (fullscreen ? ' vp-full' : '')}
      tabIndex={0}
      role="region"
      aria-label={`Video player: ${image.originalName || image.id}`}
      onKeyDown={onKey}
      onMouseMove={poke}
      onMouseLeave={() => playing && setControls(false)}
      data-testid="video-player"
      style={{ aspectRatio: image.width && image.height ? `${image.width} / ${image.height}` : '16 / 9' }}
    >
      <video
        ref={video}
        src={src && !src.startsWith('hls:') ? src : undefined}
        poster={poster}
        playsInline
        preload="metadata"
        onLoadedMetadata={onLoaded}
        onDurationChange={() => setDuration(video.current.duration || duration)}
        onTimeUpdate={onTime}
        onProgress={updateBuffered}
        onPlay={() => {
          setPlaying(true);
          poke();
        }}
        onPause={() => {
          setPlaying(false);
          setControls(true);
        }}
        onEnded={() => setPlaying(false)}
        onWaiting={() => setWaiting(true)}
        onPlaying={() => setWaiting(false)}
        onCanPlay={() => setWaiting(false)}
        onError={() => {
          const v = video.current;
          if (src && v && v.error) setError(v.error.message || 'This video could not be played in this browser');
        }}
        onClick={onSurfaceClick}
        data-testid="video-element"
      />

      {(waiting || (!src && !error)) && !preparing && (
        <div className="vp-center" aria-hidden="true">
          <Loader2 className="vp-spin" size={44} />
        </div>
      )}
      {preparing && (
        <div className="vp-center vp-note" role="status">
          <Loader2 className="vp-spin" size={32} />
          <span>{preparing}</span>
        </div>
      )}
      {error && (
        <div className="vp-center vp-note" role="alert">
          <AlertTriangle size={30} />
          <span>{error}</span>
          <div className="row">
            <button type="button" className="vp-pill" onClick={() => {
                const v = video.current;
                resume.current = { time: v ? v.currentTime : 0, play: true };
                setAttempt((n) => n + 1);
              }}>
              <RotateCcw size={15} /> Try again
            </button>
            {quality !== 'original' && (
              <button type="button" className="vp-pill" onClick={() => pickQuality('original')}>
                Original
              </button>
            )}
          </div>
        </div>
      )}
      {!playing && src && !error && !preparing && !waiting && (
        <button type="button" className="vp-big" onClick={toggle} aria-label="Play" data-testid="video-big-play">
          {video.current && video.current.ended ? <RotateCcw size={34} /> : <Play size={38} fill="currentColor" />}
        </button>
      )}
      {flash && <div className="vp-flash">{flash}</div>}

      {menu === 'help' && (
        <div className="vp-menu vp-help" role="dialog" aria-label="Keys">
          {[
            ['Space / K', 'play, pause'],
            ['← →', '5 s back / on'],
            ['J L', '10 s back / on'],
            ['↑ ↓', 'volume'],
            ['M', 'sound on / off'],
            ['F', 'full screen'],
            ['P', 'picture in picture'],
            ['C', 'subtitles on / off'],
            [', .', 'one frame (paused)'],
            ['< >', 'slower / faster'],
            ['0 … 9', 'jump to 0 … 90 %'],
          ].map(([k, v]) => (
            <div key={k}>
              <kbd>{k}</kbd> <span>{v}</span>
            </div>
          ))}
        </div>
      )}
      {menu === 'quality' && (
        <div className="vp-menu" role="menu" aria-label="Quality">
          {qualities.map((q) => (
            <button key={q.key} type="button" role="menuitemradio" aria-checked={q.key === quality} onClick={() => pickQuality(q.key)} data-testid={`quality-${q.key}`}>
              <span className="vp-tick">{q.key === quality && <Check size={14} />}</span>
              {q.label} <small>{q.sub}</small>
            </button>
          ))}
        </div>
      )}
      {menu === 'captions' && (
        <div className="vp-menu" role="menu" aria-label="Subtitles">
          <button type="button" role="menuitemradio" aria-checked={!tracks.active} onClick={() => { tracks.setActive(''); setMenu(''); }} data-testid="cc-off">
            <span className="vp-tick">{!tracks.active && <Check size={14} />}</span>
            Off
          </button>
          {tracks.subtitles.map((t) => (
            <button key={t.id} type="button" role="menuitemradio" aria-checked={t.id === tracks.active} onClick={() => { tracks.setActive(t.id); setMenu(''); }}
              data-testid={`cc-${t.id}`}>
              <span className="vp-tick">{t.id === tracks.active && <Check size={14} />}</span>
              {trackLabel(t)} {t.kind === 'captions' && <small>captions</small>}
            </button>
          ))}
        </div>
      )}
      {menu === 'chapters' && (
        <div className="vp-menu" role="menu" aria-label="Chapters">
          {chapters.map((c, i) => (
            <button key={i} type="button" role="menuitem" aria-current={chapter === c ? 'true' : undefined}
              onClick={() => {
                video.current.currentTime = c.start;
                setTime(c.start);
                setMenu('');
              }}
              data-testid={`chapter-${i}`}>
              <span className="vp-tick">{chapter === c && <Check size={14} />}</span>
              <span className="vp-chapter-title">{c.title}</span>
              <small>{clock(c.start)}</small>
            </button>
          ))}
        </div>
      )}
      {menu === 'speed' && (
        <div className="vp-menu" role="menu" aria-label="Speed">
          {SPEEDS.map((s) => (
            <button
              key={s}
              type="button"
              role="menuitemradio"
              aria-checked={s === speed}
              onClick={() => {
                setSpeed(s);
                setMenu('');
              }}
            >
              <span className="vp-tick">{s === speed && <Check size={14} />}</span>
              {s === 1 ? 'Normal' : `${s}×`}
            </button>
          ))}
        </div>
      )}

      {tracks.active && lines.length > 0 && (
        <div className="vp-captions" aria-live="polite" data-testid="video-captions">
          {lines.map((c, i) => (
            <span key={i}>{c.text}</span>
          ))}
        </div>
      )}
      <div className="vp-bottom" onClick={(e) => e.stopPropagation()}>
        <div
          ref={bar}
          className={'vp-bar' + (scrubbing ? ' vp-scrub' : '')}
          role="slider"
          tabIndex={0}
          aria-label="Position"
          aria-valuemin={0}
          aria-valuemax={Math.round(duration)}
          aria-valuenow={Math.round(time)}
          aria-valuetext={`${clock(time)} of ${clock(duration)}`}
          onPointerMove={onBarMove}
          onPointerDown={onBarDown}
          onPointerUp={onBarUp}
          onPointerLeave={() => !scrubbing && setHover(null)}
          onKeyDown={onBarKey}
          data-testid="video-bar"
        >
          <div className="vp-track">
            {buffered.map(([a, b]) => (
              <span key={a} className="vp-buffered" style={{ left: `${(a / (duration || 1)) * 100}%`, width: `${((b - a) / (duration || 1)) * 100}%` }} />
            ))}
            <span className="vp-played" style={{ width: `${progress}%` }} />
            {duration > 0 &&
              chapters
                .filter((c) => c.start > 0 && c.start < duration)
                .map((c) => <span key={c.start} className="vp-chapter-mark" style={{ left: `${(c.start / duration) * 100}%` }} data-testid="chapter-mark" />)}
            <span className="vp-knob" style={{ left: `${progress}%` }} />
          </div>
          {hover && (
            <div className="vp-preview" style={{ left: hover.x }} aria-hidden="true">
              {hover.cue && sprite ? (
                <span className="vp-sprite" style={cueStyle(sprite, hover.cue, 120)} data-testid="video-sprite" />
              ) : hover.url ? (
                <img src={hover.url} alt="" />
              ) : (
                <span className="vp-preview-empty" />
              )}
              {hoverChapter && <b>{hoverChapter.title}</b>}
              <span>{clock(hover.time)}</span>
            </div>
          )}
        </div>
        <div className="vp-row">
          <button type="button" className="vp-btn" onClick={toggle} aria-label={playing ? 'Pause' : 'Play'} data-testid="video-play">
            {playing ? <Pause size={20} fill="currentColor" /> : <Play size={20} fill="currentColor" />}
          </button>
          <button type="button" className="vp-btn vp-wide-only" onClick={() => seekBy(-10)} aria-label="10 seconds back">
            <Undo2 size={19} />
          </button>
          <button type="button" className="vp-btn vp-wide-only" onClick={() => seekBy(10)} aria-label="10 seconds on">
            <Redo2 size={19} />
          </button>
          <div className="vp-volume">
            <button type="button" className="vp-btn" onClick={() => setMuted((m) => !m)} aria-label={muted ? 'Sound on' : 'Mute'}>
              <VolIcon size={20} />
            </button>
            <input
              type="range"
              min="0"
              max="1"
              step="0.05"
              value={muted ? 0 : volume}
              onChange={(e) => setVol(Number(e.target.value))}
              aria-label="Volume"
            />
          </div>
          <span className="vp-time" data-testid="video-time">
            {clock(time)} <span className="vp-dim">/ {clock(duration)}</span>
          </span>
          {chapter && (
            <span className="vp-chapter vp-wide-only" data-testid="video-chapter">
              {chapter.title}
            </span>
          )}
          <span className="vp-grow" />
          <button type="button" className={'vp-btn vp-wide-only' + (loop ? ' vp-on' : '')} onClick={() => setLoop((x) => !x)} aria-label="Loop" aria-pressed={loop}>
            <Repeat size={18} />
          </button>
          <button type="button" className="vp-btn vp-wide-only" onClick={snapshot} aria-label="Save this frame as a picture">
            <Camera size={18} />
          </button>
          {chapters.length > 0 && (
            <button type="button" className={'vp-btn' + (menu === 'chapters' ? ' vp-on' : '')} onClick={() => setMenu((m) => (m === 'chapters' ? '' : 'chapters'))}
              aria-label="Chapters" aria-expanded={menu === 'chapters'} data-testid="video-chapters">
              <ListOrdered size={18} />
            </button>
          )}
          {tracks.subtitles.length > 0 && (
            <button type="button" className={'vp-btn' + (tracks.active ? ' vp-on' : '')} onClick={() => setMenu((m) => (m === 'captions' ? '' : 'captions'))}
              aria-label="Subtitles" aria-expanded={menu === 'captions'} data-testid="video-cc">
              <Captions size={18} />
            </button>
          )}
          <button type="button" className="vp-btn" onClick={() => setMenu((m) => (m === 'speed' ? '' : 'speed'))} aria-label={`Speed ${speed}×`} aria-expanded={menu === 'speed'}>
            <Gauge size={18} />
            {speed !== 1 && <small>{speed}×</small>}
          </button>
          <button
            type="button"
            className="vp-btn"
            onClick={() => setMenu((m) => (m === 'quality' ? '' : 'quality'))}
            aria-label={`Quality: ${qLabel}`}
            aria-expanded={menu === 'quality'}
            data-testid="video-quality"
          >
            <Settings2 size={18} />
            <small>{qLabel}</small>
          </button>
          {'pictureInPictureEnabled' in document && document.pictureInPictureEnabled && (
            <button type="button" className="vp-btn vp-wide-only" onClick={pip} aria-label="Picture in picture">
              <PictureInPicture2 size={18} />
            </button>
          )}
          <button type="button" className="vp-btn" onClick={fullscreenToggle} aria-label={fullscreen ? 'Leave full screen' : 'Full screen'}>
            {fullscreen ? <Minimize size={18} /> : <Maximize size={18} />}
          </button>
        </div>
      </div>
    </div>
  );
}
