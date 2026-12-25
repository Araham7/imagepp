// Waveform data (0.24.0): /img/fl_waveform,f_json,w_<points>/<id> answers BBC audiowaveform's JSON
// (version 2: data = min, max, min, max … as 8-bit values). The server may still be making it (202):
// ask again until it is there. The player draws it on a canvas and uses it as the scrub bar.

/**
 * Wait for the waveform data and read it.
 * @param {string} url
 * @param {AbortSignal} [signal]
 * @returns {Promise<Float32Array|null>} peaks: one value 0..1 per point (the louder side), null if there is none
 */
export async function loadPeaks(url, signal) {
  for (let i = 0; i < 120; i++) {
    const res = await fetch(url, { credentials: 'same-origin', signal });
    if (res.status === 202) {
      await new Promise((r) => setTimeout(r, 1000));
      continue;
    }
    if (!res.ok) return null;
    return readPeaks(await res.json());
  }
  return null;
}

/** audiowaveform JSON -> 0..1 per point (the bigger of |min| and |max|). */
export function readPeaks(json) {
  if (!json || !Array.isArray(json.data)) return null;
  const bits = json.bits === 16 ? 16 : 8;
  const full = bits === 16 ? 32768 : 128;
  const channels = Math.max(1, Number(json.channels) || 1);
  const step = 2 * channels;
  const n = Math.floor(json.data.length / step);
  if (!n) return null;
  const out = new Float32Array(n);
  let top = 0;
  for (let i = 0; i < n; i++) {
    let v = 0;
    for (let c = 0; c < channels; c++) {
      const lo = Math.abs(Number(json.data[i * step + c * 2]) || 0);
      const hi = Math.abs(Number(json.data[i * step + c * 2 + 1]) || 0);
      v = Math.max(v, lo, hi);
    }
    out[i] = Math.min(1, v / full);
    top = Math.max(top, out[i]);
  }
  // quiet recordings would be a flat line: scale so the loudest point fills about 90 %
  if (top > 0 && top < 0.9) for (let i = 0; i < n; i++) out[i] = (out[i] / top) * 0.9;
  return out;
}

/** n bars from the points (the loudest point of each group). */
export function bars(peaks, n) {
  const out = new Float32Array(Math.max(1, n));
  if (!peaks || !peaks.length) return out;
  for (let b = 0; b < out.length; b++) {
    const a = Math.floor((b * peaks.length) / out.length);
    const z = Math.max(a + 1, Math.floor(((b + 1) * peaks.length) / out.length));
    let v = 0;
    for (let i = a; i < z && i < peaks.length; i++) v = Math.max(v, peaks[i]);
    out[b] = v;
  }
  return out;
}

/**
 * Draw the bars: played part, the hovered part and the rest in their own colours, chapter starts as gaps.
 * @param {HTMLCanvasElement} canvas
 * @param {Float32Array|null} peaks
 * @param {{ played: number, hover: number|null, chapters?: number[], colors: { played: string, rest: string, hover: string } }} o
 *   played / hover / chapters: fractions 0..1 of the length
 */
export function drawWaveform(canvas, peaks, o) {
  const dpr = window.devicePixelRatio || 1;
  const w = canvas.clientWidth;
  const h = canvas.clientHeight;
  if (!w || !h) return;
  if (canvas.width !== Math.round(w * dpr) || canvas.height !== Math.round(h * dpr)) {
    canvas.width = Math.round(w * dpr);
    canvas.height = Math.round(h * dpr);
  }
  const g = canvas.getContext('2d');
  if (!g) return;
  g.setTransform(dpr, 0, 0, dpr, 0, 0);
  g.clearRect(0, 0, w, h);
  const bar = 3;
  const gap = 1;
  const n = Math.max(1, Math.floor(w / (bar + gap)));
  const b = peaks ? bars(peaks, n) : null;
  const mid = h / 2;
  const cuts = (o.chapters || []).map((f) => Math.round(f * n)).filter((i) => i > 0);
  for (let i = 0; i < n; i++) {
    if (cuts.includes(i)) continue;  // a chapter starts here: a small gap in the wave
    const f = (i + 0.5) / n;
    const v = b ? Math.max(0.04, b[i]) : 0.08;
    const bh = Math.max(2, v * (h - 4));
    g.fillStyle = f <= o.played ? o.colors.played : o.hover !== null && f <= o.hover ? o.colors.hover : o.colors.rest;
    g.fillRect(i * (bar + gap), mid - bh / 2, bar, bh);
  }
}
