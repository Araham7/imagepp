// Placeholder dashboard: login (cookie + CSRF token), a few numbers, live events, logout.
const $ = (id) => document.getElementById(id);
let csrf = '';
let stream = null;

async function api(method, path, body) {
  const headers = { Accept: 'application/json' };
  if (body !== undefined) headers['Content-Type'] = 'application/json';
  if (method !== 'GET' && csrf) headers['X-CSRF-Token'] = csrf;
  const res = await fetch('/api/v1' + path, {
    method, headers, credentials: 'same-origin', body: body === undefined ? undefined : JSON.stringify(body),
  });
  const data = res.status === 204 ? null : await res.json().catch(() => null);
  if (!res.ok) throw Object.assign(new Error((data && data.error) || res.statusText), { status: res.status });
  return data;
}

const mb = (n) => (n / 1048576).toFixed(1) + ' MB';

async function showMe(session) {
  csrf = session.csrfToken;
  $('login').hidden = true;
  $('me').hidden = false;
  $('who').textContent = session.app.name + ' (' + session.app.id + ')';
  $('perms').textContent = 'Permissions: ' + session.app.permissions.join(', ');
  try {
    const sys = await api('GET', '/system');
    $('version').textContent = 'imagepp ' + sys.version + ' · libvips ' + sys.libvips;
  } catch { /* not important */ }
  const dl = $('numbers');
  dl.textContent = '';
  try {
    const st = await api('GET', '/stats');
    const rows = [['Images', st.images], ['Stored', mb(st.bytes)], ['Waiting for approval', st.moderation.pending], ['In the trash', st.trash.images]];
    for (const [k, v] of rows) {
      const dt = document.createElement('dt');
      dt.textContent = k;
      const dd = document.createElement('dd');
      dd.textContent = v;
      dl.append(dt, dd);
    }
  } catch { /* a moderate-only key can't read the library */ }
  listen();
}

function listen() {
  if (stream) stream.close();
  stream = new EventSource('/api/v1/events');
  const list = $('events');
  const add = (type, ev) => {
    if (list.firstElementChild && list.firstElementChild.classList.contains('quiet')) list.textContent = '';
    const li = document.createElement('li');
    let id = '';
    try { id = JSON.parse(ev.data).id || ''; } catch { /* ignore */ }
    li.textContent = new Date().toLocaleTimeString() + '  ' + type + (id ? '  ' + id : '');
    list.prepend(li);
    while (list.children.length > 20) list.lastElementChild.remove();
  };
  for (const t of ['image.uploaded', 'image.updated', 'image.deleted', 'image.restored', 'image.purged', 'image.version_created',
    'moderation.pending', 'moderation.approved', 'moderation.rejected', 'webhook.delivered', 'webhook.failed']) {
    stream.addEventListener(t, (ev) => add(t, ev));
  }
}

function showLogin(message) {
  if (stream) stream.close();
  csrf = '';
  $('me').hidden = true;
  $('login').hidden = false;
  $('login-error').textContent = message || '';
  $('key').focus();
}

$('login').addEventListener('submit', async (e) => {
  e.preventDefault();
  $('login-error').textContent = '';
  try {
    const s = await api('POST', '/session', { key: $('key').value });
    $('key').value = '';
    await showMe(s);
  } catch (err) {
    showLogin(err.message);
  }
});

$('logout').addEventListener('click', async () => {
  try { await api('DELETE', '/session'); } catch { /* the cookie is cleared anyway */ }
  showLogin('Logged out.');
});

api('GET', '/session').then(showMe).catch(() => showLogin(''));
