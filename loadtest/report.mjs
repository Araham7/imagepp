#!/usr/bin/env node
// Turns the JSON results of run-all.sh into a Markdown report (tables + Mermaid charts).
//   node loadtest/report.mjs loadtest/results/<run>  > REPORT.md
import fs from 'node:fs';
import path from 'node:path';

const dir = process.argv[2];
if (!dir) { console.error('usage: report.mjs <results dir>'); process.exit(2); }
const raw = path.join(dir, 'raw');
const order = (d) => ['sqlite', 'soak', 'interference', 'jobs', 'postgres-1', 'postgres-2', 'postgres-redis', 'limits'].findIndex((x) => d.startsWith(x));
const rounds = fs.existsSync(raw) ? fs.readdirSync(raw).filter((d) => fs.statSync(path.join(raw, d)).isDirectory()).sort((a, b) => order(a) - order(b) || a.localeCompare(b)) : [];
const data = {};
let machine = null;
for (const r of rounds) {
  data[r] = {};
  for (const f of fs.readdirSync(path.join(raw, r)).filter((f) => f.endsWith('.json'))) {
    const j = JSON.parse(fs.readFileSync(path.join(raw, r, f), 'utf8'));
    data[r][j.scenario + (j.background ? '+' + j.background.scenario : '')] = j;
    machine ||= j.machine;
  }
}
const fmt = (x) => (x === undefined || x === null ? '–' : typeof x === 'number' ? (x >= 100 ? Math.round(x).toLocaleString('en-US') : String(x)) : String(x));
const ms = (x) => (x >= 1000 ? (x / 1000).toFixed(x >= 10000 ? 0 : 1) + ' s' : (x >= 10 ? Math.round(x) : x) + ' ms');
const out = [];
const p = (s = '') => out.push(s);

p('# imagepp load test report');
p();
if (machine) {
  p(`Machine: **${machine.cpu}**, ${machine.cores} cores, ${machine.ramGB} GB RAM, ${machine.os}, Node ${machine.node}.`);
  p(`Server pinned to cores \`${machine.serverCores}\`, load tool to \`${machine.loaderCores}\` (both on the same machine, over localhost: no network limit).`);
}
p();
p('How to read it:');
p();
p('- **VUs** (virtual users) are clients that send a request, wait for the answer and send the next one at once (no pause). 8 VUs can mean thousands of requests per second. **mixed-users** and **hls-viewers** are different: their VUs pause like people (0.5–1.5 s between clicks; one video segment per segment length), so there VUs ≈ real people.');
p('- **Smooth** = the highest step with p95 under the scenario\'s target and under 1 % errors. **Broke at** = the step where errors went over 5 % or p95 over 5 × the target (the test stops there).');
p('- **≈ people** for the closed-loop scenarios: requests per second at the smooth step, if one person causes about 1 such request per second while using a site. A page with 20 thumbnails viewed every 20 s is 1 request/s.');
p('- **load tool CPU** near 100 % means the load tool (one Node.js process on one core), not imagepp, was the limit of that step: imagepp could do more.');
p('- Server CPU is in % of one core (300 % = 3 cores busy). RAM is imagepp plus its ffmpeg child processes.');
p('- Numbers come from this machine only. Other machines (an Oracle Ampere A1 VM, a NUC) give other numbers: run `loadtest/run-all.sh` there.');
p();

for (const r of rounds) {
  const scs = Object.values(data[r]);
  if (!scs.length) continue;
  p(`## ${r}`);
  p();
  const label = scs.find((s) => s.bases)?.bases;
  if (label) p(`Servers: ${label.map((b) => '`' + b + '`').join(', ')}`), p();
  const normal = scs.filter((s) => s.steps);
  if (normal.length) {
    p('| Scenario | Target p95 | Smooth up to | Best op/s (smooth) | p95 there | ≈ people | Broke at | Server CPU / RAM at the top step |');
    p('|---|---|---|---|---|---|---|---|');
    for (const s of normal) {
      const top = s.steps.at(-1);
      const sv = top?.server ? `${fmt(top.server.cpuAvg)} % / ${fmt(top.server.rssMaxMB)} MB` : '–';
      const people = s.smooth ? (['mixed-users', 'hls-viewers'].includes(s.scenario) ? fmt(s.smooth.vus) + ' (measured)' : ['upload-image', 'upload-same-file', 'upload-video', 'tus-upload', 'video-jobs'].includes(s.scenario) ? fmt(Math.round(s.smooth.bestRps * 60)) + ' per min' : fmt(Math.round(s.smooth.bestRps))) : '–';
      const broke = s.broke ? `${fmt(s.broke.vus)} VUs (${s.broke.reason})` : `not reached (max ${fmt(top?.vus)} VUs)`;
      p(`| **${s.scenario}**${s.background ? ` (with ${s.background.vus} VUs of ${s.background.scenario} beside it)` : ''} | ${ms(s.slo)} | ${s.smooth ? fmt(s.smooth.vus) + ' VUs' : '–'} | ${s.smooth ? fmt(s.smooth.bestRps) : '–'} | ${s.smooth ? ms(s.smooth.p95) : '–'} | ${people} | ${broke} | ${sv} |`);
    }
    p();
    for (const s of normal) {
      p(`<details><summary><b>${s.scenario}</b>: ${s.about}</summary>`);
      p();
      p(`${s.secondsPerStep} s per step. op = one operation (for tus-upload: one whole 16 MB file; for video-jobs: one finished transcode).`);
      p();
      p('| VUs | op/s | p50 | p95 | p99 | max | errors | MB/s | answers | server CPU avg / max | RAM max | load tool CPU |');
      p('|---|---|---|---|---|---|---|---|---|---|---|---|');
      for (const st of s.steps) {
        const codes = Object.entries(st.codes).map(([k, v]) => `${k}: ${v}`).join(', ');
        p(`| ${fmt(st.vus)} | ${fmt(st.rps)} | ${ms(st.p50)} | ${ms(st.p95)} | ${ms(st.p99)} | ${ms(st.max)} | ${st.errPct} % | ${st.mbPerSec} | ${codes} | ${st.server ? `${st.server.cpuAvg} / ${st.server.cpuMax} %` : '–'} | ${st.server ? st.server.rssMaxMB + ' MB' : '–'} | ${st.loaderCpu ?? '–'} %${st.loaderCpu > 90 ? ' (tool limit)' : ''} |`);
      }
      p();
      if (s.steps.length >= 3) {
        const xs = s.steps.map((x) => String(x.vus));
        p('```mermaid');
        p('xychart-beta');
        p(`  title "${s.scenario}: op/s by VUs"`);
        p(`  x-axis "VUs" [${xs.join(', ')}]`);
        p(`  y-axis "op/s"`);
        p(`  bar [${s.steps.map((x) => x.rps).join(', ')}]`);
        p('```');
        p();
        p('```mermaid');
        p('xychart-beta');
        p(`  title "${s.scenario}: p95 latency (ms) by VUs"`);
        p(`  x-axis "VUs" [${xs.join(', ')}]`);
        p(`  y-axis "p95 ms"`);
        p(`  line [${s.steps.map((x) => x.p95).join(', ')}]`);
        p('```');
        p();
      }
      p('</details>');
      p();
    }
  }
  const rl = data[r]['rate-limits'];
  if (rl) {
    p(`Rate limits (defaults: 60 uploads, 600 API calls per IP per 15 min): 70 uploads sent, the first **429** came at upload **#${rl.uploads.first429}** (${JSON.stringify(rl.uploads.codes)}). Resumable upload sessions created after that: ${JSON.stringify(rl.tusCreatesAfterUploadLimit)}.`);
    p();
  }
}
console.log(out.join('\n'));
