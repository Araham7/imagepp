#!/usr/bin/env node
// imagepp load tester: no npm packages, only Node.js 18+.
//
// Every scenario runs in steps. A step keeps N "virtual users" (VUs) busy for --duration seconds.
// A VU sends one request, waits for the answer, (optionally) thinks, sends the next one.
// Steps go up (1, 2, 4, 8, ...) until the server breaks: more than --stop-errors % failed
// requests or a p95 above --stop-p95 ms. The last step inside the SLO (--slo-p95 ms, < 1 % errors)
// is the "smooth" number.
//
//   node loadtest/imagepp-load.mjs <scenario|list> --base http://127.0.0.1:4000 --key <API_KEY> [options]
//
// Options (all optional):
//   --base a,b        imagepp server(s); several = round robin (several servers behind one balancer)
//   --key K           root API key (API_KEY of the server)
//   --steps 1,2,4     VUs per step (default: the scenario's own list)
//   --duration 20     seconds per step
//   --warmup 3        seconds before each step that are not measured
//   --slo-p95 ms      p95 the step must stay under to count as smooth (default: per scenario)
//   --stop-p95 ms     stop going up when p95 is above this (default 5 x SLO)
//   --stop-errors %   stop going up when more requests than this fail (default 5)
//   --pids 1,2        server process ids: CPU % and memory (RSS, with child processes like ffmpeg)
//   --out dir         write <scenario>.json there
//   --live file       write the live status (JSON) to this file every 2 s
//   --label text      shown in the live status (e.g. "sqlite" or "postgres+redis, 2 servers")
//   --background s:N  run scenario s with N VUs at the same time (not measured): does it slow the measured one?
//   --fixtures dir    images / videos to upload (default loadtest/fixtures, made by make-fixtures.sh)
import http from 'node:http';
import https from 'node:https';
import fs from 'node:fs';
import path from 'node:path';
import os from 'node:os';
import crypto from 'node:crypto';
import { fileURLToPath } from 'node:url';

const HERE = path.dirname(fileURLToPath(import.meta.url));

// ---------------------------------------------------------------- arguments
const argv = process.argv.slice(2);
const opt = { _: [] };
for (let i = 0; i < argv.length; i++) {
  const a = argv[i];
  if (a.startsWith('--')) {
    const k = a.slice(2);
    const v = argv[i + 1] && !argv[i + 1].startsWith('--') ? argv[++i] : 'true';
    opt[k] = v;
  } else opt._.push(a);
}
const BASES = (opt.base || 'http://127.0.0.1:4000').split(',').map((s) => s.replace(/\/$/, ''));
const KEY = opt.key || process.env.API_KEY || '';
const DURATION = Number(opt.duration || 20);
const WARMUP = Number(opt.warmup || 3);
const STOP_ERRORS = Number(opt['stop-errors'] || 5);
const PIDS = (opt.pids || '').split(',').filter(Boolean).map(Number);
const FIX = opt.fixtures || path.join(HERE, 'fixtures');
const LIVE = opt.live || '';
const LABEL = opt.label || '';
const TIMEOUT = Number(opt.timeout || 30000);

// ---------------------------------------------------------------- HTTP
const agents = new Map();
function agentFor(u) {
  const k = u.protocol + u.host;
  if (!agents.has(k)) {
    const A = u.protocol === 'https:' ? https.Agent : http.Agent;
    agents.set(k, new A({ keepAlive: true, maxSockets: Infinity, maxFreeSockets: 4096 }));
  }
  return agents.get(k);
}
let rr = 0;
function pickBase() { return BASES[rr++ % BASES.length]; }

// one request; resolves {status, bytes, ms, headers, body?} (never rejects; network errors -> status 0)
function request(r) {
  return new Promise((resolve) => {
    const base = r.base || pickBase();
    const u = new URL(base + r.path);
    const lib = u.protocol === 'https:' ? https : http;
    const t0 = process.hrtime.bigint();
    const headers = { ...(r.headers || {}) };
    if (r.auth !== false && KEY && !headers.Authorization) headers.Authorization = 'Bearer ' + KEY;
    if (r.body && headers['Content-Length'] === undefined) headers['Content-Length'] = Buffer.byteLength(r.body);
    let done = false;
    const finish = (o) => {
      if (done) return;
      done = true;
      o.ms = Number(process.hrtime.bigint() - t0) / 1e6;
      resolve(o);
    };
    const req = lib.request(u, { method: r.method || 'GET', headers, agent: agentFor(u) }, (res) => {
      let bytes = 0;
      const keep = r.keepBody ? [] : null;
      res.on('data', (c) => { bytes += c.length; if (keep) keep.push(c); });
      res.on('end', () => finish({ status: res.statusCode, bytes, headers: res.headers, body: keep ? Buffer.concat(keep) : null }));
      res.on('error', (e) => finish({ status: 0, bytes, error: e.code || e.message }));
    });
    req.setTimeout(TIMEOUT, () => { req.destroy(new Error('timeout')); });
    req.on('error', (e) => finish({ status: 0, bytes: 0, error: e.message === 'timeout' ? 'timeout' : e.code || e.message }));
    if (r.body) req.end(r.body); else req.end();
  });
}
async function json(r) {
  const o = await request({ ...r, keepBody: true });
  try { o.json = JSON.parse(o.body.toString()); } catch { o.json = null; }
  return o;
}
function multipart(fields, file) {
  const b = '----ipp' + crypto.randomBytes(8).toString('hex');
  const parts = [];
  for (const [k, v] of Object.entries(fields)) parts.push(Buffer.from(`--${b}\r\nContent-Disposition: form-data; name="${k}"\r\n\r\n${v}\r\n`));
  if (file) {
    parts.push(Buffer.from(`--${b}\r\nContent-Disposition: form-data; name="file"; filename="${file.name}"\r\nContent-Type: ${file.type}\r\n\r\n`));
    parts.push(file.data, Buffer.from('\r\n'));
  }
  parts.push(Buffer.from(`--${b}--\r\n`));
  return { body: Buffer.concat(parts), headers: { 'Content-Type': 'multipart/form-data; boundary=' + b } };
}
// a copy with a few bytes changed deep inside the picture / video data: a new file (new hash) that
// still decodes. Real users upload different files; the same bytes again would only measure
// imagepp's duplicate search (see the upload-same-file scenario).
function unique(buf) {
  const b = Buffer.from(buf);
  for (let k = 0; k < 8; k++) {
    for (let t = 0; t < 50; t++) {
      const i = Math.floor(b.length * (0.5 + Math.random() * 0.4));
      if (b[i] === 0xff || b[i - 1] === 0xff || b[i + 1] === 0xff) continue;
      b[i] = Math.floor(Math.random() * 0xfe);
      if (b[i] === 0xff) b[i] = 0;
      break;
    }
  }
  return b;
}
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
const rnd = (a, b) => a + Math.floor(Math.random() * (b - a + 1));
const pick = (arr) => arr[Math.floor(Math.random() * arr.length)];

// ---------------------------------------------------------------- server CPU / memory (light: /proc once per second)
const TICK = os.constants?.signals ? 100 : 100; // Linux USER_HZ
function procTree(pids) {
  // the given processes and all their children (ffmpeg runs as a child of imagepp)
  const all = new Set(pids);
  if (!pids.length) return all;
  let kids = new Map();
  try {
    for (const d of fs.readdirSync('/proc')) {
      if (!/^\d+$/.test(d)) continue;
      try {
        const s = fs.readFileSync(`/proc/${d}/stat`, 'utf8');
        const ppid = Number(s.slice(s.lastIndexOf(')') + 2).split(' ')[1]);
        if (!kids.has(ppid)) kids.set(ppid, []);
        kids.get(ppid).push(Number(d));
      } catch {}
    }
  } catch { return all; }
  const stack = [...pids];
  while (stack.length) { const p = stack.pop(); for (const k of kids.get(p) || []) if (!all.has(k)) { all.add(k); stack.push(k); } }
  return all;
}
function sampleProcs(pids) {
  let ticks = 0, rss = 0, threads = 0, fds = 0;
  for (const p of procTree(pids)) {
    try {
      const s = fs.readFileSync(`/proc/${p}/stat`, 'utf8');
      const f = s.slice(s.lastIndexOf(')') + 2).split(' ');
      ticks += Number(f[11]) + Number(f[12]);       // utime + stime
      rss += Number(f[21]) * 4096;                   // rss pages
      if (pids.includes(p)) {
        threads += Number(f[17]);
        try { fds += fs.readdirSync(`/proc/${p}/fd`).length; } catch {}
      }
    } catch {}
  }
  return { ticks, rss, threads, fds, t: Date.now() };
}
class ProcMonitor {
  constructor(pids) { this.pids = pids; this.samples = []; this.timer = null; this.last = null; this.dead = new Map(); }
  start() {
    if (!this.pids.length) return;
    this.last = sampleProcs(this.pids);
    this.samples = [];
    this.timer = setInterval(() => {
      const s = sampleProcs(this.pids);
      // children that finished take their ticks with them: count only increases
      const dt = (s.t - this.last.t) / 1000;
      const cpu = Math.max(0, (s.ticks - this.last.ticks) / TICK / dt) * 100;
      this.samples.push({ cpu, rss: s.rss, threads: s.threads, fds: s.fds });
      this.last = s;
    }, 1000);
  }
  stop() {
    clearInterval(this.timer);
    if (!this.samples.length) return null;
    const cpus = this.samples.map((x) => x.cpu);
    return {
      cpuAvg: round(cpus.reduce((a, b) => a + b, 0) / cpus.length),
      cpuMax: round(Math.max(...cpus)),
      rssMaxMB: round(Math.max(...this.samples.map((x) => x.rss)) / 1048576),
      rssEndMB: round(this.samples.at(-1).rss / 1048576),
      threads: Math.max(...this.samples.map((x) => x.threads)),
      fds: Math.max(...this.samples.map((x) => x.fds)),
    };
  }
  now() { return this.samples.at(-1) || null; }
}
const round = (x, d = 1) => Math.round(x * 10 ** d) / 10 ** d;

// ---------------------------------------------------------------- statistics
function pct(sorted, p) {
  if (!sorted.length) return 0;
  const i = Math.min(sorted.length - 1, Math.max(0, Math.ceil((p / 100) * sorted.length) - 1));
  return sorted[i];
}
class Stats {
  constructor() { this.lat = []; this.codes = {}; this.errors = {}; this.bytes = 0; this.ok = 0; this.fail = 0; this.window = []; }
  add(o, okFn) {
    const good = okFn(o);
    if (good) this.ok++; else this.fail++;
    this.lat.push(o.ms);
    this.bytes += o.bytes || 0;
    const c = o.status || o.error || 'error';
    this.codes[c] = (this.codes[c] || 0) + 1;
    if (!good && o.error) this.errors[o.error] = (this.errors[o.error] || 0) + 1;
    this.window.push([Date.now(), o.ms, good]);
  }
  recent(ms = 5000) {
    const t = Date.now() - ms;
    while (this.window.length && this.window[0][0] < t) this.window.shift();
    const l = this.window.map((x) => x[1]).sort((a, b) => a - b);
    const bad = this.window.filter((x) => !x[2]).length;
    return { rps: round(this.window.length / (ms / 1000)), p50: round(pct(l, 50)), p95: round(pct(l, 95)), p99: round(pct(l, 99)), errPct: this.window.length ? round((bad / this.window.length) * 100, 2) : 0 };
  }
  summary(seconds) {
    const l = this.lat.slice().sort((a, b) => a - b);
    const n = l.length;
    return {
      requests: n,
      rps: round(n / seconds),
      okPerSec: round(this.ok / seconds),
      errPct: n ? round((this.fail / n) * 100, 2) : 0,
      p50: round(pct(l, 50)), p90: round(pct(l, 90)), p95: round(pct(l, 95)), p99: round(pct(l, 99)), max: round(l[n - 1] || 0),
      mbPerSec: round(this.bytes / seconds / 1048576, 2),
      codes: this.codes,
      errors: this.errors,
    };
  }
}

// ---------------------------------------------------------------- live status file
const live = { started: new Date().toISOString(), label: LABEL };
let liveTimer = null;
function liveStart(get) {
  if (!LIVE) return;
  liveTimer = setInterval(() => {
    try { fs.writeFileSync(LIVE + '.tmp', JSON.stringify({ ...live, ...get(), at: new Date().toISOString() })); fs.renameSync(LIVE + '.tmp', LIVE); } catch {}
  }, 2000);
}
function liveStop() { clearInterval(liveTimer); }

// ---------------------------------------------------------------- fixtures
function fixture(name) {
  const p = path.join(FIX, name);
  if (!fs.existsSync(p)) throw new Error(`fixture ${p} missing: run loadtest/make-fixtures.sh first`);
  return fs.readFileSync(p);
}
async function uploadFile(file, fields = {}) {
  const m = multipart(fields, file);
  return json({ method: 'POST', path: '/api/v1/upload', body: m.body, headers: m.headers });
}
async function seedImages(n, prefix) {
  const photo = { name: 'photo.jpg', type: 'image/jpeg', data: fixture('photo-1920.jpg') };
  const ids = [];
  for (let i = 0; i < n; i++) {
    const id = `${prefix}${i}`;
    const got = await json({ path: `/api/v1/images/${id}` });
    if (got.status === 200) { ids.push(id); continue; }
    const r = await uploadFile(photo, { id, folder: 'loadtest', tags: 'loadtest' });
    if (r.status !== 201) throw new Error(`seed upload ${id}: ${r.status} ${r.body}`);
    ids.push(id);
  }
  return ids;
}
async function seedVideo(id) {
  const got = await json({ path: `/api/v1/images/${id}` });
  if (got.status === 200) return id;
  const video = { name: 'clip.mp4', type: 'video/mp4', data: fixture('clip-720p.mp4') };
  const r = await uploadFile(video, { id, folder: 'loadtest' });
  if (r.status !== 201) throw new Error(`seed video ${id}: ${r.status} ${r.body}`);
  return id;
}
// GET a URL until it is ready (video results answer 202 while the job runs)
async function untilReady(p, maxMs = 900000) {
  const t = Date.now();
  for (;;) {
    const r = await request({ path: p, auth: false, keepBody: true });
    if (r.status !== 202) return r;
    if (Date.now() - t > maxMs) return r;
    await sleep(500);
  }
}

// ---------------------------------------------------------------- scenarios
// each: steps, slo (p95 ms), seed(ctx), run(ctx, vu) -> one action (may send several requests,
// counts as one "operation"), ok(result), think (ms between operations, default 0)
const okStatus = (...s) => (o) => s.includes(o.status);
const S = {};

S.health = {
  about: 'GET /health (storage + database check): the server\'s own floor',
  steps: [1, 4, 16, 64, 256, 512, 1024, 2048], slo: 50,
  run: () => request({ path: '/health', auth: false }), ok: okStatus(200),
};

S.original = {
  about: 'GET /img/<id>: the original 1920x1280 JPEG (~0.4 MB) from disk',
  steps: [1, 4, 16, 64, 256, 512, 1024, 2048], slo: 100,
  seed: async (c) => { c.ids = await seedImages(20, 'lt-orig-'); },
  run: (c) => request({ path: `/img/${pick(c.ids)}`, auth: false }), ok: okStatus(200),
};

S['cache-hit'] = {
  about: 'GET /img/w_400,f_webp/<id> that is already in the transform cache (X-Cache: HIT)',
  steps: [1, 4, 16, 64, 256, 512, 1024, 2048], slo: 100,
  seed: async (c) => {
    c.ids = await seedImages(20, 'lt-orig-');
    for (const id of c.ids) await request({ path: `/img/w_400,f_webp/${id}`, auth: false });
  },
  run: (c) => request({ path: `/img/w_400,f_webp/${pick(c.ids)}`, auth: false }),
  ok: (o) => o.status === 200,
};

S['cache-miss'] = {
  about: 'GET /img/w_<new>,h_<new>,c_fill,f_webp/<id>: a new transformation every time (libvips render, then stored)',
  steps: [1, 2, 4, 8, 16, 32, 64, 128, 256], slo: 1000,
  seed: async (c) => { c.ids = await seedImages(20, 'lt-orig-'); c.n = Date.now() % 100000; },
  // a width / height pair never asked before: always a real render
  run: (c) => { const n = c.n++; const w = 200 + (n % 1200); const h = 150 + (Math.floor(n / 1200) % 900); return request({ path: `/img/w_${w},h_${h},c_fill,q_${60 + (n % 30)},f_webp/${pick(c.ids)}`, auth: false }); },
  ok: okStatus(200),
};

S['upload-image'] = {
  about: 'POST /api/v1/upload: a 1920x1280 JPEG (~0.4 MB), metadata stripped, stored, indexed',
  steps: [1, 2, 4, 8, 16, 32, 64, 128, 256], slo: 1000,
  seed: async (c) => { c.photo = { name: 'photo.jpg', type: 'image/jpeg', data: fixture('photo-1920.jpg') }; },
  run: (c) => { const m = multipart({ folder: 'loadtest/up', tags: 'loadtest' }, { ...c.photo, data: unique(c.photo.data) }); return request({ method: 'POST', path: '/api/v1/upload', body: m.body, headers: m.headers }); },
  ok: okStatus(201),
};

S['upload-same-file'] = {
  about: 'POST /api/v1/upload of the SAME JPEG again and again (ON_DUPLICATE=allow): every upload looks up all earlier copies',
  steps: [1, 4, 16], slo: 1000, duration: 60,
  seed: async (c) => { c.photo = { name: 'photo.jpg', type: 'image/jpeg', data: fixture('photo-small.jpg') }; },
  run: async (c) => { const m = multipart({ folder: 'loadtest/same' }, c.photo); const r = await json({ method: 'POST', path: '/api/v1/upload', body: m.body, headers: m.headers }); if (r.json && Array.isArray(r.json.duplicates)) c.lastDuplicates = r.json.duplicates.length; return r; },
  ok: okStatus(201),
};

S['api-read'] = {
  about: 'API reads with the key: GET /api/v1/images/<id> and GET /api/v1/images?folder=loadtest&limit=20 (half each)',
  steps: [1, 4, 16, 64, 128, 256, 512, 1024], slo: 200,
  seed: async (c) => { c.ids = await seedImages(20, 'lt-orig-'); },
  run: (c) => Math.random() < 0.5 ? request({ path: `/api/v1/images/${pick(c.ids)}` }) : request({ path: '/api/v1/images?folder=loadtest&limit=20' }),
  ok: okStatus(200),
};

S['api-write'] = {
  about: 'API writes: PATCH /api/v1/images/<id> (tags + context), one database write each',
  steps: [1, 4, 16, 64, 128, 256, 512], slo: 300,
  seed: async (c) => { c.ids = await seedImages(20, 'lt-orig-'); },
  run: (c) => request({ method: 'PATCH', path: `/api/v1/images/${pick(c.ids)}`, headers: { 'Content-Type': 'application/json' }, body: JSON.stringify({ tags: ['loadtest', 't' + rnd(1, 50)], context: { n: String(rnd(1, 1e6)) } }) }),
  ok: okStatus(200),
};

S['signed-url'] = {
  about: 'Private images: POST /api/v1/sign/url (app key) and GET the signed /img/s--…--/w_300/<id> (half each)',
  steps: [1, 4, 16, 64, 256, 512, 1024], slo: 200,
  seed: async (c) => {
    c.ids = await seedImages(5, 'lt-orig-');
    const id = 'lt-private';
    if ((await json({ path: `/api/v1/images/${id}` })).status !== 200) {
      const r = await uploadFile({ name: 'p.jpg', type: 'image/jpeg', data: fixture('photo-1920.jpg') }, { id, access: 'private' });
      if (r.status !== 201) throw new Error('private upload ' + r.status + ' ' + r.body);
    }
    const app = await json({ method: 'POST', path: '/api/v1/apps', headers: { 'Content-Type': 'application/json' }, body: JSON.stringify({ name: 'loadtest-' + Date.now(), permissions: ['read', 'upload'] }) });
    if (app.status !== 201) throw new Error('app: ' + app.status + ' ' + app.body);
    c.appKey = app.json.id + ':' + app.json.secret;
    c.appAuth = 'Bearer ' + c.appKey;
    const s = await json({ method: 'POST', path: '/api/v1/sign/url', headers: { 'Content-Type': 'application/json', Authorization: c.appAuth }, body: JSON.stringify({ id, transformation: 'w_300' }) });
    if (s.status !== 200) throw new Error('sign: ' + s.status + ' ' + s.body);
    c.signed = new URL(s.json.url, 'http://x').pathname;
  },
  run: (c) => Math.random() < 0.5
    ? request({ method: 'POST', path: '/api/v1/sign/url', headers: { 'Content-Type': 'application/json', Authorization: c.appAuth }, body: JSON.stringify({ id: 'lt-private', transformation: 'w_' + rnd(100, 900) }) })
    : request({ path: c.signed, auth: false }),
  ok: okStatus(200),
};

S['embed-token'] = {
  about: 'POST /api/v1/embed/token (Media Library widget session) with an app key',
  steps: [1, 4, 16, 64, 128, 256], slo: 300,
  seed: async (c) => {
    const app = await json({ method: 'POST', path: '/api/v1/apps', headers: { 'Content-Type': 'application/json' }, body: JSON.stringify({ name: 'loadtest-embed-' + Date.now(), permissions: ['read'] }) });
    if (app.status !== 201) throw new Error('app: ' + app.status + ' ' + app.body);
    c.appAuth = 'Bearer ' + app.json.id + ':' + app.json.secret;
  },
  run: (c) => request({ method: 'POST', path: '/api/v1/embed/token', headers: { 'Content-Type': 'application/json', Authorization: c.appAuth }, body: JSON.stringify({ origin: 'https://shop.example.com', ttl: 600 }) }),
  ok: okStatus(200),
};

S['range'] = {
  about: 'Video playback from the original: GET /img/<video> with Range: bytes=<1 MB piece> (206)',
  steps: [1, 4, 16, 64, 256, 512, 1024], slo: 200,
  seed: async (c) => { c.vid = await seedVideo('lt-video'); const h = await request({ method: 'HEAD', path: '/img/lt-video', auth: false }); c.size = Number(h.headers['content-length']); },
  run: (c) => { const s = rnd(0, Math.max(0, c.size - 1048576)); return request({ path: '/img/lt-video', auth: false, headers: { Range: `bytes=${s}-${s + 1048575}` } }); },
  ok: okStatus(206),
};

S['hls-viewers'] = {
  about: 'HLS viewers: each VU plays the stream: master + variant playlist, then one segment per segment length (real-time playback)',
  steps: [1, 10, 50, 100, 250, 500, 1000, 2000, 4000], slo: 500, viewers: true,
  seed: async (c) => {
    c.vid = await seedVideo('lt-video');
    const m = await untilReady('/img/sp_hls/lt-video');
    if (m.status !== 200) throw new Error('hls master ' + m.status);
    c.master = '/img/sp_hls/lt-video';
    const variants = m.body.toString().split('\n').filter((l) => l && !l.startsWith('#'));
    c.variants = [];
    for (const v of variants) {
      const p = new URL(v, 'http://x' + c.master).pathname;
      const pl = await request({ path: p, auth: false, keepBody: true });
      const segs = pl.body.toString().split('\n').filter((l) => l && !l.startsWith('#')).map((s) => new URL(s, 'http://x' + p).pathname);
      const dur = Number((pl.body.toString().match(/#EXT-X-TARGETDURATION:(\d+)/) || [0, 4])[1]);
      c.variants.push({ playlist: p, segs, dur });
    }
  },
  // one operation = one segment; a viewer starts with the playlists
  run: async (c, vu) => {
    if (!vu.v) {
      vu.v = pick(c.variants); vu.i = 0;
      const a = await request({ path: c.master, auth: false });
      if (a.status !== 200) return a;
      const b = await request({ path: vu.v.playlist, auth: false });
      if (b.status !== 200) return b;
    }
    const r = await request({ path: vu.v.segs[vu.i++ % vu.v.segs.length], auth: false });
    return r;
  },
  think: (vu) => (vu.v ? vu.v.dur * 1000 : 2000), // one segment per segment length: real-time playback
  ok: okStatus(200, 206),
};

S['video-jobs'] = {
  about: 'Video transcodes: each VU asks for a new w_<n>,f_mp4 of the 10 s 720p clip and waits until it is ready (202 -> 200); MEDIA_WORKERS decides how many run at once',
  steps: [1, 2, 4, 8, 16], slo: 60000, duration: 60,
  seed: async (c) => { c.vid = await seedVideo('lt-video'); c.n = Date.now() % 50000; },
  run: async (c) => { const w = 240 + 2 * (c.n++ % 400); return untilReady(`/img/w_${w},f_mp4/lt-video`); },
  ok: okStatus(200),
};

S['upload-video'] = {
  about: 'POST /api/v1/upload of the 10 s 720p MP4 (~2 MB): ffprobe checks it, metadata removed, poster made',
  steps: [1, 2, 4, 8, 16, 32, 64], slo: 3000,
  seed: async (c) => { c.video = { name: 'clip.mp4', type: 'video/mp4', data: fixture('clip-720p.mp4') }; },
  run: (c) => { const m = multipart({ folder: 'loadtest/video' }, { ...c.video, data: unique(c.video.data) }); return request({ method: 'POST', path: '/api/v1/upload', body: m.body, headers: m.headers }); },
  ok: okStatus(201),
};

S['tus-upload'] = {
  about: 'Resumable (tus) upload of a 16 MB file in 1 MB pieces: POST /api/v1/uploads, 16 x PATCH, then POST /api/v1/upload {upload}; one operation = one whole file',
  steps: [1, 2, 4, 8, 16, 32, 64], slo: 10000,
  seed: async (c) => { c.data = fixture('big-16mb.mp4'); },
  run: async (c) => {
    const t0 = Date.now(); let bytes = 0;
    const data = unique(c.data);
    const base = pickBase();
    const cr = await json({ base, method: 'POST', path: '/api/v1/uploads', headers: { 'Upload-Length': String(data.length), 'Tus-Resumable': '1.0.0', 'Upload-Metadata': 'filename ' + Buffer.from('big.mp4').toString('base64') } });
    if (cr.status !== 201) return { ...cr, ms: Date.now() - t0 };
    const sid = cr.json.id; const piece = 1048576;
    for (let off = 0; off < data.length; off += piece) {
      const chunk = data.subarray(off, off + piece);
      const p = await request({ base, method: 'PATCH', path: `/api/v1/uploads/${sid}`, body: chunk, headers: { 'Content-Type': 'application/offset+octet-stream', 'Upload-Offset': String(off), 'Tus-Resumable': '1.0.0' } });
      bytes += chunk.length;
      if (p.status !== 204) return { ...p, ms: Date.now() - t0, step: 'patch' };
    }
    const m = multipart({ upload: sid, folder: 'loadtest/tus' });
    const fin = await request({ base, method: 'POST', path: '/api/v1/upload', body: m.body, headers: m.headers });
    return { ...fin, ms: Date.now() - t0, bytes };
  },
  ok: okStatus(201),
};

// real users: think time 0.5..1.5 s, a mix like a shop / blog using imagepp
S['mixed-users'] = {
  about: 'Real users (think 0.5-1.5 s): 80 % cached thumbnails, 8 % originals, 5 % new transforms, 4 % API reads, 2 % image uploads, 1 % HLS segments',
  steps: [10, 50, 100, 250, 500, 1000, 1500, 2000, 3000, 4000, 6000, 8000], slo: 500, duration: 30,
  seed: async (c) => {
    await S['cache-hit'].seed(c);
    c.photo = { name: 'photo.jpg', type: 'image/jpeg', data: fixture('photo-1920.jpg') };
    c.n = Date.now() % 100000;
    try { await S['hls-viewers'].seed(c); } catch { c.variants = null; }
  },
  run: (c) => {
    const x = Math.random() * 100;
    if (x < 80) return request({ path: `/img/w_400,f_webp/${pick(c.ids)}`, auth: false });
    if (x < 88) return request({ path: `/img/${pick(c.ids)}`, auth: false });
    if (x < 93) { const n = c.n++; return request({ path: `/img/w_${200 + (n % 1200)},h_${150 + (Math.floor(n / 1200) % 900)},c_fill,f_webp/${pick(c.ids)}`, auth: false }); }
    if (x < 97) return request({ path: `/api/v1/images/${pick(c.ids)}` });
    if (x < 99 || !c.variants) { const m = multipart({ folder: 'loadtest/mixed' }, { ...c.photo, data: unique(c.photo.data) }); return request({ method: 'POST', path: '/api/v1/upload', body: m.body, headers: m.headers }); }
    const v = pick(c.variants); return request({ path: pick(v.segs), auth: false });
  },
  think: () => rnd(500, 1500),
  ok: okStatus(200, 201, 206),
};

// rate limits: are the limits really applied (and not more)?
S['rate-limits'] = {
  about: 'Checks: UPLOAD_RATE_LIMIT / API_RATE_LIMIT give 429 at the right count (run on a server with the default limits)',
  special: true,
};

// ---------------------------------------------------------------- the step runner
async function runStep(sc, ctx, vus, seconds, onLive) {
  const stats = new Stats();
  let stop = false, measuring = false;
  const startAt = Date.now();
  const loops = [];
  for (let i = 0; i < vus; i++) {
    loops.push((async () => {
      const vu = { i };
      // spread the start of viewers / users over the warm-up, like real arrivals
      if (sc.think) await sleep(Math.random() * Math.min(WARMUP * 1000, sc.think(vu)));
      while (!stop) {
        const o = await sc.run(ctx, vu);
        if (measuring && !stop) stats.add(o, sc.ok);
        if (sc.think && !stop) await sleep(sc.think(vu));
      }
    })());
  }
  onLive(() => stats.recent(), vus);
  await sleep(WARMUP * 1000);
  measuring = true;
  const t0 = Date.now();
  const cpu0 = process.cpuUsage();
  await sleep(seconds * 1000);
  stop = true;
  const measured = (Date.now() - t0) / 1000;
  const cpu1 = process.cpuUsage(cpu0);
  // the load tool's own CPU: near 100 % = the tool, not the server, is the limit of this step
  const loaderCpu = round(((cpu1.user + cpu1.system) / 1e6 / measured) * 100);
  // in-flight requests finish (or time out) before the next step
  await Promise.race([Promise.all(loops), sleep(TIMEOUT + 2000)]);
  return { vus, seconds: round(measured), ...stats.summary(measured), loaderCpu, wallSeconds: round((Date.now() - startAt) / 1000) };
}

async function runScenario(name) {
  const sc = S[name];
  if (!sc) throw new Error('unknown scenario ' + name);
  if (sc.special) return runRateLimits();
  const steps = opt.steps ? opt.steps.split(',').map(Number) : sc.steps;
  const slo = Number(opt['slo-p95'] || sc.slo);
  const stopP95 = Number(opt['stop-p95'] || slo * 5);
  const seconds = Number(opt.duration || sc.duration || DURATION);
  const ctx = {};
  process.stderr.write(`\n== ${name}: ${sc.about}\n   SLO p95 < ${slo} ms and < 1 % errors; stop at p95 > ${stopP95} ms or > ${STOP_ERRORS} % errors\n`);
  if (sc.seed) await sc.seed(ctx);
  const mon = new ProcMonitor(PIDS);
  const results = [];
  let current = { vus: 0, recent: () => ({}) };
  live.scenario = name;
  liveStart(() => {
    const p = mon.now();
    return { step: `${results.length + 1}/${steps.length}`, vus: current.vus, ...current.recent(), cpuPct: p ? round(p.cpu) : null, rssMB: p ? round(p.rss / 1048576) : null };
  });
  // --background <scenario>:<vus>: other traffic at the same time, not measured
  // (does one kind of work slow down another, e.g. renders slowing cached thumbnails?)
  let bgStop = false; const bgLoops = []; let bg = null;
  if (opt.background) {
    const [bn, bv] = opt.background.split(':');
    const bsc = S[bn]; if (!bsc) throw new Error('unknown background scenario ' + bn);
    const bctx = {}; if (bsc.seed) await bsc.seed(bctx);
    const bstats = new Stats();
    bg = { scenario: bn, vus: Number(bv), stats: bstats };
    for (let i = 0; i < Number(bv); i++) bgLoops.push((async () => { const vu = { i }; while (!bgStop) { const o = await bsc.run(bctx, vu); bstats.add(o, bsc.ok); if (bsc.think) await sleep(bsc.think(vu)); } })());
    await sleep(2000);
  }
  let broke = null;
  for (const vus of steps) {
    mon.start();
    const r = await runStep(sc, ctx, vus, seconds, (recent, v) => { current = { vus: v, recent }; });
    r.server = mon.stop();
    r.smooth = r.errPct < 1 && r.p95 < slo;
    results.push(r);
    const sv = (r.server ? ` cpu ${r.server.cpuAvg}% rss ${r.server.rssMaxMB} MB` : '') + ` tool ${r.loaderCpu}%`;
    process.stderr.write(`   ${String(vus).padStart(5)} VUs  ${String(r.rps).padStart(8)} op/s  p50 ${r.p50}  p95 ${r.p95}  p99 ${r.p99} ms  err ${r.errPct}%${sv}  ${JSON.stringify(r.codes)}${r.smooth ? '' : '  <- over SLO'}\n`);
    if (r.errPct > STOP_ERRORS || r.p95 > stopP95) { broke = { vus, reason: r.errPct > STOP_ERRORS ? `${r.errPct} % errors` : `p95 ${r.p95} ms` }; break; }
    // a short rest so the server's queues drain before the next step
    await sleep(2000);
  }
  liveStop();
  let background = null;
  if (bg) { bgStop = true; await Promise.race([Promise.all(bgLoops), sleep(TIMEOUT + 2000)]); const t = bg.stats.lat.length; background = { scenario: bg.scenario, vus: bg.vus, requests: t, errPct: t ? round((bg.stats.fail / t) * 100, 2) : 0, codes: bg.stats.codes }; }
  const smooth = results.filter((r) => r.smooth);
  const best = smooth.length ? smooth.reduce((a, b) => (b.rps > a.rps ? b : a)) : null;
  const out = {
    scenario: name, about: sc.about, label: LABEL, bases: BASES, slo, stopP95, stopErrors: STOP_ERRORS, secondsPerStep: seconds,
    machine: machine(), at: new Date().toISOString(),
    smooth: best ? { vus: Math.max(...smooth.map((r) => r.vus)), bestRps: best.rps, atVus: best.vus, p95: best.p95 } : null,
    broke, background, steps: results,
  };
  if (opt.out) { fs.mkdirSync(opt.out, { recursive: true }); fs.writeFileSync(path.join(opt.out, `${name}${bg ? '+' + bg.scenario : ''}.json`), JSON.stringify(out, null, 2)); }
  return out;
}

// rate limits: 429 exactly after the limit, from one IP
async function runRateLimits() {
  process.stderr.write('\n== rate-limits\n');
  const photo = { name: 'p.jpg', type: 'image/jpeg', data: fixture('photo-small.jpg') };
  const codes = [];
  for (let i = 0; i < 70; i++) { const m = multipart({ folder: 'loadtest/rl' }, photo); codes.push((await request({ method: 'POST', path: '/api/v1/upload', body: m.body, headers: m.headers })).status); }
  const first429 = codes.indexOf(429) + 1;
  const tus = [];
  for (let i = 0; i < 20; i++) tus.push((await request({ method: 'POST', path: '/api/v1/uploads', headers: { 'Upload-Length': '10', 'Tus-Resumable': '1.0.0' } })).status);
  const out = { scenario: 'rate-limits', machine: machine(), uploads: { sent: 70, first429, codes: count(codes) }, tusCreatesAfterUploadLimit: count(tus) };
  process.stderr.write(`   uploads: first 429 at #${first429} ${JSON.stringify(out.uploads.codes)}; tus creates after that: ${JSON.stringify(out.tusCreatesAfterUploadLimit)}\n`);
  if (opt.out) { fs.mkdirSync(opt.out, { recursive: true }); fs.writeFileSync(path.join(opt.out, 'rate-limits.json'), JSON.stringify(out, null, 2)); }
  return out;
}
const count = (a) => a.reduce((m, x) => ((m[x] = (m[x] || 0) + 1), m), {});

function machine() {
  const cpus = os.cpus();
  return { cpu: cpus[0]?.model, cores: cpus.length, ramGB: round(os.totalmem() / 1073741824), os: `${os.type()} ${os.release()} ${os.arch()}`, node: process.version, serverCores: opt['server-cores'] || null, loaderCores: opt['loader-cores'] || null };
}

// ---------------------------------------------------------------- main
const what = opt._[0];
if (!what || what === 'list') {
  for (const [k, v] of Object.entries(S)) console.log(`${k.padEnd(14)} ${v.about}`);
  process.exit(0);
}
const names = what === 'all' ? Object.keys(S).filter((k) => !S[k].special) : what.split(',');
const all = [];
for (const n of names) {
  try { all.push(await runScenario(n)); } catch (e) { process.stderr.write(`   ${n} failed: ${e.message}\n`); all.push({ scenario: n, failed: e.message }); }
}
console.log(JSON.stringify(all.map((r) => ({ scenario: r.scenario, smooth: r.smooth, broke: r.broke, failed: r.failed })), null, 2));
for (const a of agents.values()) a.destroy();
