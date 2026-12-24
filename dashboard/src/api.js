// Talks to imagepp's /api/v1 with the dashboard's session cookie.
// Requests that change something carry the CSRF token from the login.

let csrfToken = '';
let onLoggedOut = () => {};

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
