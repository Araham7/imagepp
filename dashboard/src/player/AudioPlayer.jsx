// The dashboard's audio player (0.24.0): one <audio> with our own controls, the waveform as the scrub bar.
//
//  - the waveform comes from the server as data (fl_waveform,f_json: min / max points), drawn on a canvas;
//    the played part in the accent colour, the hovered part lighter; click or drag to jump
//  - chapters (fl_chapters,f_json): small gaps in the wave, the chapter's name while hovering, a list to jump
//  - subtitles (fl_subtitles:<track>): the current line under the wave, a menu to pick the language
//  - ±10 s, speed, volume, loop; keys: space / k play, ← → 5 s, j l 10 s, ↑ ↓ volume, m mute, c subtitles,
//    0-9 jump to 0-90 %, < > speed, Home / End
//  - a file the browser can't play: "Play as MP3" asks the server for an MP3 (and waits while it is made)
import { useCallback, useEffect, useRef, useState } from 'react';
import { AlertTriangle, Captions, Check, Gauge, ListOrdered, Loader2, Pause, Play, Redo2, Repeat, Undo2, Volume1, Volume2, VolumeX } from 'lucide-react';
import { clock } from './VideoPlayer.jsx';
import { drawWaveform, loadPeaks } from './waveform.js';
import { trackLabel, useMediaTracks } from './tracks.js';
import { activeCues, chapterAt } from './vtt.js';

const SPEEDS = [0.5, 0.75, 1, 1.25, 1.5, 1.75, 2];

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

function cssColor(el, name, fallback) {
  const v = el ? window.getComputedStyle(el).getPropertyValue(name).trim() : '';
  return v || fallback;
}

/**
 * @param {object} props
 * @param {object} props.image the record (id, version, duration, tracks)
 * @param {(transformation: string) => Promise<string>} props.urlFor a URL for a transformation ("" = the original)
 */
export default function AudioPlayer({ image, urlFor }) {
  const wrap = useRef(null);
  const audio = useRef(null);
  const canvas = useRef(null);
  const waveBox = useRef(null);
  const [tx, setTx] = useState('');  // '' = the original, 'f_mp3' when the browser can't play it
  const [src, setSrc] = useState('');
  const [preparing, setPreparing] = useState('');
  const [error, setError] = useState('');
  const [peaks, setPeaks] = useState(null);
  const [peaksState, setPeaksState] = useState('loading');  // loading | ready | none
  const [playing, setPlaying] = useState(false);
  const [time, setTime] = useState(0);
  const [duration, setDuration] = useState((image.duration || 0) / 1000);
  const [volume, setVolume] = useState(() => store.get('volume', 1));
  const [muted, setMuted] = useState(() => store.get('muted', false));
  const [speed, setSpeed] = useState(() => store.get('speed', 1));
  const [loop, setLoop] = useState(false);
  const [menu, setMenu] = useState('');  // '' | 'speed' | 'captions' | 'chapters'
  const [hover, setHover] = useState(null);  // { f, x }
  const [scrubbing, setScrubbing] = useState(false);
  const tracks = useMediaTracks(image, urlFor);
  const chapters = tracks.chapters;

  // ---- the source (the original; MP3 made by the server if the browser can't play the original)
  useEffect(() => {
    const ctrl = new AbortController();
    let off = false;
    (async () => {
      setError('');
      try {
        const url = await urlFor(tx);
        if (off) return;
        if (tx) {  // the server may still be making it (202)
          for (let i = 0; ; i++) {
            const r = await fetch(url, { headers: { Range: 'bytes=0-0' }, credentials: 'same-origin', signal: ctrl.signal });
            if (r.status !== 202) {
              if (!r.ok && r.status !== 206) throw new Error(`The server answered ${r.status}`);
              break;
            }
            if (i > 200) throw new Error('The server is taking too long');
            setPreparing('Making an MP3 on the server…');
            await new Promise((done) => setTimeout(done, 1500));
            if (off) return;
          }
        }
        setPreparing('');
        setSrc(url);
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
  }, [tx, urlFor, image.id, image.version]);

  // ---- the waveform data
  useEffect(() => {
    const ctrl = new AbortController();
    let off = false;
    setPeaks(null);
    setPeaksState('loading');
    (async () => {
      try {
        const url = await urlFor('fl_waveform,f_json,w_1200');
        const p = await loadPeaks(url, ctrl.signal);
        if (off) return;
        setPeaks(p);
        setPeaksState(p ? 'ready' : 'none');
      } catch {
        if (!off) setPeaksState('none');
      }
    })();
    return () => {
      off = true;
      ctrl.abort();
    };
  }, [urlFor, image.id, image.version]);

  // ---- media state
  useEffect(() => {
    const a = audio.current;
    if (!a) return;
    a.volume = volume;
    a.muted = muted;
    store.set('volume', volume);
    store.set('muted', muted);
  }, [volume, muted]);
  useEffect(() => {
    if (audio.current) audio.current.playbackRate = speed;
    store.set('speed', speed);
  }, [speed]);
  useEffect(() => {
    if (audio.current) audio.current.loop = loop;
  }, [loop]);

  // ---- drawing (on every change, and when the box changes size)
  const draw = useCallback(() => {
    const c = canvas.current;
    if (!c) return;
    const el = wrap.current;
    drawWaveform(c, peaks, {
      played: duration ? time / duration : 0,
      hover: hover ? hover.f : null,
      chapters: duration ? chapters.map((ch) => ch.start / duration) : [],
      colors: {
        played: cssColor(el, '--accent', '#4f46e5'),
        hover: cssColor(el, '--ap-hover', 'rgba(79,70,229,.45)'),
        rest: cssColor(el, '--ap-rest', 'rgba(120,128,150,.45)'),
      },
    });
  }, [peaks, time, duration, hover, chapters]);
  useEffect(() => {
    draw();
  }, [draw]);
  useEffect(() => {
    if (!waveBox.current || typeof ResizeObserver === 'undefined') return undefined;
    const ro = new ResizeObserver(() => draw());
    ro.observe(waveBox.current);
    return () => ro.disconnect();
  }, [draw]);

  // ---- actions
  const toggle = useCallback(() => {
    const a = audio.current;
    if (!a || !src) return;
    if (a.paused || a.ended) a.play().catch((e) => setError(e.message));
    else a.pause();
  }, [src]);
  const seekTo = useCallback(
    (t) => {
      const a = audio.current;
      if (!a) return;
      const d = a.duration || duration;
      a.currentTime = Math.max(0, Math.min(Math.max(0, d - 0.05), t));
      setTime(a.currentTime);
    },
    [duration],
  );
  const seekBy = useCallback((d) => audio.current && seekTo(audio.current.currentTime + d), [seekTo]);
  const setVol = (x) => {
    const n = Math.max(0, Math.min(1, x));
    setVolume(n);
    if (n > 0) setMuted(false);
  };

  const onKey = (e) => {
    const a = audio.current;
    if (!a || e.altKey || e.ctrlKey || e.metaKey) return;
    const k = e.key;
    let done = true;
    if (k === ' ' || k === 'k') toggle();
    else if (k === 'ArrowLeft') seekBy(-5);
    else if (k === 'ArrowRight') seekBy(5);
    else if (k === 'j') seekBy(-10);
    else if (k === 'l') seekBy(10);
    else if (k === 'Home') seekTo(0);
    else if (k === 'End') seekTo((a.duration || duration) - 0.1);
    else if (k === 'ArrowUp') setVol(volume + 0.1);
    else if (k === 'ArrowDown') setVol(volume - 0.1);
    else if (k === 'm') setMuted((x) => !x);
    else if (k === 'c') tracks.toggle();
    else if (/^[0-9]$/.test(k)) seekTo(((a.duration || duration) * Number(k)) / 10);
    else if (k === '<' || k === '>') {
      const i = SPEEDS.indexOf(speed);
      setSpeed(SPEEDS[Math.max(0, Math.min(SPEEDS.length - 1, (i < 0 ? 2 : i) + (k === '>' ? 1 : -1)))]);
    } else if (k === 'Escape') setMenu('');
    else done = false;
    if (done) e.preventDefault();
  };

  // ---- the waveform as the scrub bar
  const at = (clientX) => {
    const r = waveBox.current.getBoundingClientRect();
    const f = Math.max(0, Math.min(1, (clientX - r.left) / r.width));
    return { f, x: clientX - r.left, w: r.width };
  };
  const onMove = (e) => {
    if (!duration) return;
    const p = at(e.clientX);
    setHover({ f: p.f, x: Math.max(50, Math.min(p.w - 50, p.x)) });
    if (scrubbing) setTime(p.f * duration);
  };
  const onDown = (e) => {
    if (!duration) return;
    e.currentTarget.setPointerCapture(e.pointerId);
    setScrubbing(true);
    setTime(at(e.clientX).f * duration);
  };
  const onUp = (e) => {
    if (!scrubbing) return;
    setScrubbing(false);
    seekTo(at(e.clientX).f * duration);
    if (e.pointerType !== 'mouse') setHover(null);
  };

  const lines = activeCues(tracks.cues, time);
  const chapter = chapterAt(chapters, time);
  const hoverTime = hover ? hover.f * duration : 0;
  const hoverChapter = hover ? chapterAt(chapters, hoverTime) : null;
  const VolIcon = muted || volume === 0 ? VolumeX : volume < 0.5 ? Volume1 : Volume2;

  return (
    <div
      ref={wrap}
      className="ap"
      tabIndex={0}
      role="region"
      aria-label={`Audio player: ${image.originalName || image.id}`}
      onKeyDown={onKey}
      data-testid="audio-player"
    >
      <audio
        ref={audio}
        src={src || undefined}
        preload="metadata"
        onLoadedMetadata={() => {
          const a = audio.current;
          setDuration(a.duration || (image.duration || 0) / 1000);
          a.playbackRate = speed;
        }}
        onDurationChange={() => audio.current.duration && setDuration(audio.current.duration)}
        onTimeUpdate={() => !scrubbing && setTime(audio.current.currentTime)}
        onPlay={() => setPlaying(true)}
        onPause={() => setPlaying(false)}
        onEnded={() => setPlaying(false)}
        onError={() => {
          const a = audio.current;
          if (src && a && a.error) setError(tx ? 'This sound could not be played' : 'This browser can not play this file');
        }}
        data-testid="audio-element"
      />
      <div
        ref={waveBox}
        className={'ap-wave' + (scrubbing ? ' ap-scrub' : '')}
        role="slider"
        tabIndex={0}
        aria-label="Position"
        aria-valuemin={0}
        aria-valuemax={Math.round(duration)}
        aria-valuenow={Math.round(time)}
        aria-valuetext={`${clock(time)} of ${clock(duration)}${chapter ? `, ${chapter.title}` : ''}`}
        onPointerMove={onMove}
        onPointerDown={onDown}
        onPointerUp={onUp}
        onPointerLeave={() => !scrubbing && setHover(null)}
        onKeyDown={(e) => {
          if (e.key === 'ArrowLeft' || e.key === 'ArrowRight') {
            e.stopPropagation();
            e.preventDefault();
            seekBy(e.key === 'ArrowRight' ? 5 : -5);
          }
        }}
        data-testid="audio-wave"
        data-peaks={peaksState}
      >
        <canvas ref={canvas} aria-hidden="true" data-testid="audio-waveform" />
        {peaksState === 'loading' && (
          <span className="ap-wave-note">
            <Loader2 className="vp-spin" size={16} /> Drawing the waveform…
          </span>
        )}
        {hover && (
          <span className="ap-tip" style={{ left: hover.x }} aria-hidden="true">
            {hoverChapter && <b>{hoverChapter.title}</b>}
            {clock(hoverTime)}
          </span>
        )}
      </div>
      {tracks.active && (
        <div className="ap-caption" aria-live="polite" data-testid="audio-caption">
          {lines.length ? lines.map((c, i) => <span key={i}>{c.text}</span>) : <span className="ap-caption-empty">…</span>}
        </div>
      )}
      {(error || preparing) && (
        <div className={'ap-note' + (error ? ' ap-error' : '')} role={error ? 'alert' : 'status'}>
          {error ? <AlertTriangle size={16} /> : <Loader2 className="vp-spin" size={16} />}
          <span>{error || preparing}</span>
          {error && !tx && (
            <button type="button" className="btn small" onClick={() => setTx('f_mp3')}>
              Play as MP3
            </button>
          )}
        </div>
      )}
      <div className="ap-row">
        <button type="button" className="ap-btn ap-main" onClick={toggle} disabled={!src} aria-label={playing ? 'Pause' : 'Play'} data-testid="audio-play">
          {playing ? <Pause size={20} fill="currentColor" /> : <Play size={20} fill="currentColor" />}
        </button>
        <button type="button" className="ap-btn" onClick={() => seekBy(-10)} aria-label="10 seconds back">
          <Undo2 size={18} />
        </button>
        <button type="button" className="ap-btn" onClick={() => seekBy(10)} aria-label="10 seconds on">
          <Redo2 size={18} />
        </button>
        <span className="ap-time" data-testid="audio-time">
          {clock(time)} <span className="muted">/ {clock(duration)}</span>
        </span>
        {chapter && (
          <span className="ap-chapter" data-testid="audio-chapter">
            {chapter.title}
          </span>
        )}
        <span className="vp-grow" />
        {chapters.length > 0 && (
          <button type="button" className={'ap-btn' + (menu === 'chapters' ? ' ap-on' : '')} onClick={() => setMenu((m) => (m === 'chapters' ? '' : 'chapters'))}
            aria-label="Chapters" aria-expanded={menu === 'chapters'} data-testid="audio-chapters">
            <ListOrdered size={18} />
          </button>
        )}
        {tracks.subtitles.length > 0 && (
          <button type="button" className={'ap-btn' + (tracks.active ? ' ap-on' : '')} onClick={() => setMenu((m) => (m === 'captions' ? '' : 'captions'))}
            aria-label="Subtitles" aria-expanded={menu === 'captions'} data-testid="audio-cc">
            <Captions size={18} />
          </button>
        )}
        <button type="button" className={'ap-btn' + (loop ? ' ap-on' : '')} onClick={() => setLoop((x) => !x)} aria-label="Loop" aria-pressed={loop}>
          <Repeat size={17} />
        </button>
        <button type="button" className="ap-btn" onClick={() => setMenu((m) => (m === 'speed' ? '' : 'speed'))} aria-label={`Speed ${speed}×`} aria-expanded={menu === 'speed'}>
          <Gauge size={17} />
          {speed !== 1 && <small>{speed}×</small>}
        </button>
        <div className="ap-volume">
          <button type="button" className="ap-btn" onClick={() => setMuted((m) => !m)} aria-label={muted ? 'Sound on' : 'Mute'}>
            <VolIcon size={18} />
          </button>
          <input type="range" min="0" max="1" step="0.05" value={muted ? 0 : volume} onChange={(e) => setVol(Number(e.target.value))} aria-label="Volume" />
        </div>
      </div>
      {menu === 'speed' && (
        <div className="ap-menu" role="menu" aria-label="Speed">
          {SPEEDS.map((s) => (
            <button key={s} type="button" role="menuitemradio" aria-checked={s === speed} onClick={() => { setSpeed(s); setMenu(''); }}>
              <span className="vp-tick">{s === speed && <Check size={14} />}</span>
              {s === 1 ? 'Normal' : `${s}×`}
            </button>
          ))}
        </div>
      )}
      {menu === 'captions' && (
        <div className="ap-menu" role="menu" aria-label="Subtitles">
          <button type="button" role="menuitemradio" aria-checked={!tracks.active} onClick={() => { tracks.setActive(''); setMenu(''); }}>
            <span className="vp-tick">{!tracks.active && <Check size={14} />}</span>
            Off
          </button>
          {tracks.subtitles.map((t) => (
            <button key={t.id} type="button" role="menuitemradio" aria-checked={t.id === tracks.active} onClick={() => { tracks.setActive(t.id); setMenu(''); }}
              data-testid={`audio-cc-${t.id}`}>
              <span className="vp-tick">{t.id === tracks.active && <Check size={14} />}</span>
              {trackLabel(t)} {t.kind === 'captions' && <small>captions</small>}
            </button>
          ))}
        </div>
      )}
      {menu === 'chapters' && (
        <div className="ap-menu ap-chapters" role="menu" aria-label="Chapters">
          {chapters.map((c, i) => (
            <button key={i} type="button" role="menuitem" onClick={() => { seekTo(c.start); setMenu(''); }} aria-current={chapter === c ? 'true' : undefined}
              data-testid={`audio-chapter-${i}`}>
              <span className="vp-tick">{chapter === c && <Check size={14} />}</span>
              <span className="ap-chapter-title">{c.title}</span>
              <small>{clock(c.start)}</small>
            </button>
          ))}
        </div>
      )}
    </div>
  );
}
