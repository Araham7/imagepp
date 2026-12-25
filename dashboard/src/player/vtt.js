// Subtitles and chapters (0.24.0): the server keeps them as clean WebVTT and serves them at
//   /img/fl_subtitles:<track>/<id>       (WebVTT)
//   /img/fl_chapters,f_json/<id>         {"chapters": [{"start": 0, "end": 12.5, "title": "Intro"}]}
// The players draw the text themselves (the same look in the video, the audio player and full screen).

function seconds(stamp) {
  // "01:02:03.500" or "02:03.500"
  const parts = stamp.trim().split(':').map(Number);
  if (parts.length < 2 || parts.some((n) => !Number.isFinite(n))) return NaN;
  let s = 0;
  for (const p of parts) s = s * 60 + p;
  return s;
}

const ENTITIES = { '&amp;': '&', '&lt;': '<', '&gt;': '>', '&nbsp;': '\u00a0', '&lrm;': '\u200e', '&rlm;': '\u200f', '&quot;': '"', '&#39;': "'" };

/** A cue's text as plain lines: tags out (<b>, <i>, <v Name>, <00:01.000>), entities read. */
export function plainCueText(text) {
  return String(text)
    .replace(/<[^>]*>/g, '')
    .replace(/&(amp|lt|gt|nbsp|lrm|rlm|quot|#39);/g, (m) => ENTITIES[m] || m);
}

/**
 * Read the cues of a WebVTT file.
 * @param {string} text
 * @returns {{ start: number, end: number, text: string }[]} sorted by start (empty when it isn't WebVTT)
 */
export function parseVtt(text) {
  if (typeof text !== 'string') return [];
  const lines = text.replace(/^\uFEFF/, '').split(/\r\n|\r|\n/);
  if (!/^WEBVTT(\s|$)/.test(lines[0] || '')) return [];
  const cues = [];
  for (let i = 1; i < lines.length; i++) {
    const m = /^\s*([0-9:.]+)\s+-->\s+([0-9:.]+)/.exec(lines[i]);
    if (!m) continue;
    const body = [];
    let k = i + 1;
    for (; k < lines.length && lines[k].trim() !== ''; k++) body.push(lines[k]);
    i = k;
    const start = seconds(m[1]);
    const end = seconds(m[2]);
    if (!Number.isFinite(start) || !Number.isFinite(end) || end <= start) continue;
    cues.push({ start, end, text: plainCueText(body.join('\n')) });
  }
  cues.sort((a, b) => a.start - b.start);
  return cues;
}

/** Every cue showing at time t (seconds): subtitles may overlap. */
export function activeCues(cues, t) {
  if (!cues || !cues.length) return [];
  const out = [];
  for (const c of cues) {
    if (c.start > t) break;
    if (t < c.end) out.push(c);
  }
  return out;
}

/** The chapter at time t: the last one that started (null before the first). */
export function chapterAt(chapters, t) {
  if (!chapters || !chapters.length) return null;
  let found = null;
  for (const c of chapters) {
    if (c.start <= t) found = c;
    else break;
  }
  return found;
}

/** {"chapters": [...]} from the server -> a clean, sorted list. */
export function readChapters(json) {
  const list = json && Array.isArray(json.chapters) ? json.chapters : Array.isArray(json) ? json : [];
  return list
    .filter((c) => c && Number.isFinite(Number(c.start)) && typeof c.title === 'string')
    .map((c) => ({ start: Number(c.start), end: Number(c.end) || Number(c.start), title: c.title }))
    .sort((a, b) => a.start - b.start);
}

/** "1:30 Intro" lines (the dashboard's editor) -> [{start, title}]; throws with the line number. */
export function chaptersFromLines(text) {
  const out = [];
  String(text)
    .split(/\r?\n/)
    .forEach((raw, i) => {
      const line = raw.trim();
      if (!line) return;
      const m = /^((?:\d+:)?\d{1,2}:\d{2}(?:\.\d{1,3})?|\d+(?:\.\d+)?)\s+(.+)$/.exec(line);
      if (!m) throw new Error(`Line ${i + 1}: write it like "1:30 Title"`);
      const start = m[1].includes(':') ? seconds(m[1]) : Number(m[1]);
      out.push({ start, title: m[2].trim() });
    });
  return out;
}

/** [{start, title}] -> "1:30 Title" lines. */
export function chaptersToLines(chapters) {
  const stamp = (sec) => {
    const ms = Math.max(0, Math.round(sec * 1000));
    const h = Math.floor(ms / 3600000);
    const m = Math.floor((ms % 3600000) / 60000);
    let ss = String(Math.floor((ms % 60000) / 1000)).padStart(2, '0');
    if (ms % 1000) ss += '.' + String(ms % 1000).padStart(3, '0').replace(/0+$/, '');
    return h ? `${h}:${String(m).padStart(2, '0')}:${ss}` : `${m}:${ss}`;
  };
  return (chapters || []).map((c) => `${stamp(c.start)} ${c.title}`).join('\n');
}
