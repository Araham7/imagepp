// Talks to imagepp's /api/v1 with the dashboard's session cookie.
// Requests that change something carry the CSRF token from the login.

let csrfToken = '';
let embedToken = '';  // the Media Library widget inside another site's page (no cookies there)
let onLoggedOut = () => {};

export function setEmbedToken(token) {
  embedToken = token || '';
}
export function isEmbedded() {
  return !!embedToken;
}

export function setCsrf(token) {
  csrfToken = token || '';
}
export function setLoggedOutHandler(fn) {
  onLoggedOut = fn;
}

export class ApiError extends Error {
  constructor(status, message, data) {
    super(message);
    this.status = status;
    this.data = data;
  }
}

function query(params) {
  if (!params) return '';
  const q = new URLSearchParams();
  for (const [k, v] of Object.entries(params)) {
    if (v === undefined || v === null || v === '' || v === false) continue;
    q.set(k, Array.isArray(v) ? v.join(',') : String(v));
  }
  const s = q.toString();
  return s ? '?' + s : '';
}

export async function api(method, path, { body, params, form, signal } = {}) {
  const headers = { Accept: 'application/json' };
  if (method !== 'GET' && method !== 'HEAD' && csrfToken) headers['X-CSRF-Token'] = csrfToken;
  if (embedToken) headers['X-Imagepp-Session'] = embedToken;
  let payload;
  if (form) payload = form;
  else if (body !== undefined) {
    headers['Content-Type'] = 'application/json';
    payload = JSON.stringify(body);
  }
  let res;
  try {
    res = await fetch('/api/v1' + path + query(params), { method, headers, body: payload, credentials: 'same-origin', signal });
  } catch (e) {
    if (e.name === 'AbortError') throw e;
    throw new ApiError(0, 'The server can not be reached. Check your connection.');
  }
  const text = res.status === 204 ? '' : await res.text();
  let data = null;
  if (text) {
    try {
      data = JSON.parse(text);
    } catch {
      data = { error: text.slice(0, 200) };
    }
  }
  if (!res.ok) {
    const message = (data && data.error) || res.statusText || 'Request failed';
    if (res.status === 401 && path !== '/session') onLoggedOut(message);
    throw new ApiError(res.status, message, data);
  }
  return data;
}

export const get = (path, params, opts) => api('GET', path, { ...opts, params });
export const post = (path, body, params) => api('POST', path, { body: body ?? {}, params });
export const put = (path, body) => api('PUT', path, { body });
export const patch = (path, body) => api('PATCH', path, { body });
export const del = (path, params) => api('DELETE', path, { params });

// multipart upload with progress (fetch has no upload progress)
export function upload(path, formData, onProgress, method = 'POST') {
  return new Promise((resolve, reject) => {
    const xhr = new XMLHttpRequest();
    xhr.open(method, '/api/v1' + path);
    xhr.withCredentials = true;
    xhr.setRequestHeader('Accept', 'application/json');
    if (csrfToken) xhr.setRequestHeader('X-CSRF-Token', csrfToken);
    if (embedToken) xhr.setRequestHeader('X-Imagepp-Session', embedToken);
    xhr.upload.onprogress = (e) => {
      if (e.lengthComputable && onProgress) onProgress(e.loaded / e.total);
    };
    xhr.onload = () => {
      let data = null;
      try {
        data = JSON.parse(xhr.responseText);
      } catch {
        data = { error: xhr.responseText.slice(0, 200) };
      }
      if (xhr.status >= 200 && xhr.status < 300) resolve(data);
      else {
        if (xhr.status === 401) onLoggedOut((data && data.error) || 'Logged out');
        reject(new ApiError(xhr.status, (data && data.error) || 'Upload failed', data));
      }
    };
    xhr.onerror = () => reject(new ApiError(0, 'The server can not be reached. Check your connection.'));
    xhr.send(formData);
  });
}

// POST JSON, get a picture back (the editor's AI steps): {blob, headers}
export async function postForBlob(path, body, signal) {
  const headers = { Accept: 'image/*, application/json', 'Content-Type': 'application/json' };
  if (csrfToken) headers['X-CSRF-Token'] = csrfToken;
  if (embedToken) headers['X-Imagepp-Session'] = embedToken;
  let res;
  try {
    res = await fetch('/api/v1' + path, { method: 'POST', headers, body: JSON.stringify(body), credentials: 'same-origin', signal });
  } catch (e) {
    if (e.name === 'AbortError') throw e;
    throw new ApiError(0, 'The server can not be reached. Check your connection.');
  }
  if (!res.ok) {
    let data = null;
    try {
      data = await res.json();
    } catch {
      data = null;
    }
    if (res.status === 401) onLoggedOut((data && data.error) || 'Logged out');
    throw new ApiError(res.status, (data && data.error) || res.statusText || 'Request failed', data);
  }
  return { blob: await res.blob(), headers: res.headers };
}

// ---- resumable upload (Stage 11, tus 1.0) for big videos and sounds
// The file goes up in pieces; a dropped connection only re-sends the piece that failed.
// `fields` are the usual upload fields (folder, tags, id ...); they are sent when the pieces are in.
function sendPiece(url, offset, blob, onProgress) {
  return new Promise((resolve, reject) => {
    const xhr = new XMLHttpRequest();
    xhr.open('PATCH', url);
    xhr.withCredentials = true;
    xhr.setRequestHeader('Tus-Resumable', '1.0.0');
    xhr.setRequestHeader('Upload-Offset', String(offset));
    xhr.setRequestHeader('Content-Type', 'application/offset+octet-stream');
    if (csrfToken) xhr.setRequestHeader('X-CSRF-Token', csrfToken);
    if (embedToken) xhr.setRequestHeader('X-Imagepp-Session', embedToken);
    xhr.upload.onprogress = (e) => e.lengthComputable && onProgress && onProgress(e.loaded);
    xhr.onload = () => {
      if (xhr.status === 204) resolve(Number(xhr.getResponseHeader('Upload-Offset')));
      else if (xhr.status === 409) resolve(-1);  // the server has a different offset: ask it
      else {
        let msg = 'Upload failed';
        try {
          msg = JSON.parse(xhr.responseText).error || msg;
        } catch {
          /* keep the default */
        }
        if (xhr.status === 401) onLoggedOut(msg);
        reject(new ApiError(xhr.status, msg));
      }
    };
    xhr.onerror = () => reject(new ApiError(0, 'The connection dropped'));
    xhr.send(blob);
  });
}

async function serverOffset(url) {
  const res = await fetch(url, { method: 'HEAD', credentials: 'same-origin', headers: { 'Tus-Resumable': '1.0.0' } });
  if (!res.ok) throw new ApiError(res.status, res.status === 404 ? 'The upload expired on the server; start again' : 'Upload failed');
  return Number(res.headers.get('Upload-Offset'));
}

const b64 = (s) => btoa(unescape(encodeURIComponent(s)));

export async function resumableUpload(file, fields, { chunkBytes = 8 * 1024 * 1024, onProgress, signal } = {}) {
  const headers = { 'Tus-Resumable': '1.0.0', 'Upload-Length': String(file.size), 'Upload-Metadata': 'filename ' + b64(file.name || 'upload') };
  if (csrfToken) headers['X-CSRF-Token'] = csrfToken;
  if (embedToken) headers['X-Imagepp-Session'] = embedToken;
  const res = await fetch('/api/v1/uploads', { method: 'POST', headers, credentials: 'same-origin', signal });
  if (!res.ok) {
    let msg = 'Upload failed';
    try {
      msg = (await res.json()).error || msg;
    } catch {
      /* keep the default */
    }
    if (res.status === 401) onLoggedOut(msg);
    throw new ApiError(res.status, msg);
  }
  const url = new URL(res.headers.get('Location'), location.href).pathname;
  let offset = 0;
  let tries = 0;
  while (offset < file.size) {
    if (signal && signal.aborted) {
      fetch(url, { method: 'DELETE', credentials: 'same-origin', headers: csrfToken ? { 'X-CSRF-Token': csrfToken } : {} }).catch(() => {});
      throw new DOMException('Cancelled', 'AbortError');
    }
    try {
      const end = Math.min(file.size, offset + chunkBytes);
      const base = offset;
      const next = await sendPiece(url, offset, file.slice(offset, end), (sent) => onProgress && onProgress((base + sent) / file.size));
      offset = next < 0 ? await serverOffset(url) : next;
      tries = 0;
    } catch (e) {
      if (e.status || ++tries > 5) throw e;  // the server said no, or the network stays down
      await new Promise((r) => setTimeout(r, 1000 * 2 ** tries));
      offset = await serverOffset(url).catch(() => offset);
    }
  }
  const form = new FormData();
  form.append('upload', url.split('/').pop());
  for (const [k, v] of Object.entries(fields || {})) if (v !== undefined && v !== null && v !== '') form.append(k, v);
  return api('POST', '/upload', { form, signal });
}

// is this file a video or a sound (by its type, or its name when the browser does not know)
export function isMediaFile(file) {
  if (/^(video|audio)\//.test(file.type)) return true;
  return /\.(mp4|m4v|mov|webm|mkv|mp3|m4a|wav|ogg|oga|opus|flac|weba)$/i.test(file.name || '');
}
