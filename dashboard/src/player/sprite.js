// Timeline pictures (0.22.0): the server makes one sheet of small pictures (fl_sprite) and a WebVTT
// file (fl_sprite,f_vtt) that says which part of the sheet shows which time:
//
//   00:00:02.000 --> 00:00:04.000
//   https://…/img/v3/fl_sprite/clip#xywh=160,0,160,90
//
// One request for the whole video instead of one picture per hover position.

function seconds(stamp) {
  // "01:02:03.500" or "02:03.500"
  const parts = stamp.trim().split(':').map(Number);
  if (parts.some((n) => !Number.isFinite(n))) return NaN;
  let s = 0;
  for (const p of parts) s = s * 60 + p;
  return s;
}

/**
 * Read the cues of a sprite VTT.
 * @param {string} text the WebVTT text
 * @param {string} [base] the VTT's own URL (relative sheet URLs are taken from it)
 * @returns {{ url: string, width: number, height: number, cues: { start: number, end: number, x: number, y: number, w: number, h: number }[] } | null}
 */
export function parseSpriteVtt(text, base) {
  if (typeof text !== 'string' || !/^WEBVTT/.test(text)) return null;
  const lines = text.split(/\r?\n/);
  const cues = [];
  let url = '';
  for (let i = 0; i < lines.length; i++) {
    const m = /^\s*([0-9:.]+)\s+-->\s+([0-9:.]+)/.exec(lines[i]);
    if (!m) continue;
    const ref = (lines[i + 1] || '').trim();
    const hash = ref.indexOf('#xywh=');
    if (hash < 0) continue;
    const xywh = ref.slice(hash + 6).split(',').map(Number);
    if (xywh.length !== 4 || xywh.some((n) => !Number.isFinite(n))) continue;
    let sheet = ref.slice(0, hash);
    try {
      sheet = new URL(sheet, base || window.location.href).href;
    } catch {
      continue;
    }
    if (!url) url = sheet;
    if (sheet !== url) continue;  // one sheet per file
    const [x, y, w, h] = xywh;
    cues.push({ start: seconds(m[1]), end: seconds(m[2]), x, y, w, h });
  }
  if (!cues.length) return null;
  let width = 0;
  let height = 0;
  for (const c of cues) {
    width = Math.max(width, c.x + c.w);
    height = Math.max(height, c.y + c.h);
  }
  return { url, width, height, cues };
}

/** The cue for a time (seconds): the one it falls in, else the nearest. */
export function cueAt(sprite, t) {
  if (!sprite || !sprite.cues.length) return null;
  const cues = sprite.cues;
  for (const c of cues) if (t >= c.start && t < c.end) return c;
  return t < cues[0].start ? cues[0] : cues[cues.length - 1];
}

/**
 * CSS for one picture of the sheet, shown `boxWidth` pixels wide.
 * @returns {{ width: string, height: string, backgroundImage: string, backgroundSize: string, backgroundPosition: string }}
 */
export function cueStyle(sprite, cue, boxWidth) {
  const k = boxWidth / cue.w;
  return {
    width: `${Math.round(cue.w * k)}px`,
    height: `${Math.round(cue.h * k)}px`,
    backgroundImage: `url("${sprite.url.replace(/"/g, '%22')}")`,
    backgroundSize: `${Math.round(sprite.width * k)}px ${Math.round(sprite.height * k)}px`,
    backgroundPosition: `${-Math.round(cue.x * k)}px ${-Math.round(cue.y * k)}px`,
  };
}
