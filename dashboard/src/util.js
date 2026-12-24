export function bytes(n) {
  if (n === undefined || n === null) return '';
  if (n < 1024) return n + ' B';
  const u = ['KB', 'MB', 'GB', 'TB'];
  let v = n / 1024;
  let i = 0;
  while (v >= 1024 && i < u.length - 1) {
    v /= 1024;
    i++;
  }
  return (v >= 100 ? v.toFixed(0) : v >= 10 ? v.toFixed(1) : v.toFixed(2)) + ' ' + u[i];
}

export function number(n) {
  return new Intl.NumberFormat().format(n || 0);
}

export function dateTime(sec) {
  if (!sec) return '';
  return new Date(sec * 1000).toLocaleString(undefined, { dateStyle: 'medium', timeStyle: 'short' });
}

export function ago(sec) {
  if (!sec) return 'never';
  const d = Date.now() / 1000 - sec;
  if (d < 0) return 'in ' + ago(Date.now() / 1000 + (Date.now() / 1000 - sec)).replace(' ago', '');
  if (d < 45) return 'just now';
  if (d < 3600) return Math.round(d / 60) + ' min ago';
  if (d < 86400) return Math.round(d / 3600) + ' h ago';
  if (d < 86400 * 30) return Math.round(d / 86400) + ' days ago';
  return new Date(sec * 1000).toLocaleDateString();
}

export function until(sec) {
  const d = sec - Date.now() / 1000;
  if (d <= 0) return 'now';
  if (d < 3600) return 'in ' + Math.max(1, Math.round(d / 60)) + ' min';
  if (d < 86400) return 'in ' + Math.round(d / 3600) + ' h';
  return 'in ' + Math.round(d / 86400) + ' days';
}

export function splitTags(s) {
  return String(s || '')
    .split(/[,\s]+/)
    .map((t) => t.trim())
    .filter(Boolean);
}

export async function copy(text) {
  try {
    await navigator.clipboard.writeText(text);
    return true;
  } catch {
    // older browsers / plain http: fall back to a hidden textarea
    const t = document.createElement('textarea');
    t.value = text;
    t.style.position = 'fixed';
    t.style.opacity = '0';
    document.body.appendChild(t);
    t.select();
    let ok = false;
    try {
      ok = document.execCommand('copy');
    } catch {
      ok = false;
    }
    t.remove();
    return ok;
  }
}

export function contextToText(ctx) {
  return Object.entries(ctx || {})
    .map(([k, v]) => `${k}=${v}`)
    .join('\n');
}

export function textToContext(text) {
  const out = {};
  for (const line of String(text || '').split('\n')) {
    const i = line.indexOf('=');
    if (i <= 0) continue;
    const k = line.slice(0, i).trim();
    const v = line.slice(i + 1).trim();
    if (k) out[k] = v;
  }
  return out;
}

export const PERMISSIONS = ['upload', 'read', 'write', 'admin', 'moderate'];
export const PERMISSION_HELP = {
  upload: 'add new images',
  read: 'list and see images, sign URLs',
  write: 'edit, move, delete, restore',
  admin: 'everything, incl. keys, webhooks, settings',
  moderate: 'approve or reject images',
};

// milliseconds -> "1:05" / "1:02:03"
export function duration(ms) {
  if (!ms && ms !== 0) return '';
  const t = Math.round(ms / 1000);
  const h = Math.floor(t / 3600);
  const m = Math.floor((t % 3600) / 60);
  const sec = String(t % 60).padStart(2, '0');
  return h ? `${h}:${String(m).padStart(2, '0')}:${sec}` : `${m}:${sec}`;
}
