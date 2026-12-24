import { useEffect, useRef, useState } from 'react';
import { Link } from 'react-router-dom';
import { CheckCircle2, CloudUpload, Film, Link2, Music, XCircle } from 'lucide-react';
import { get, isMediaFile, resumableUpload, upload } from '../api.js';
import { useSession } from '../session.jsx';
import { Button, Card, Field, PageHead, TagInput, useLoad, useToast } from '../ui.jsx';
import { bytes, duration } from '../util.js';
import { useSuggestions } from './Library.jsx';

let nextId = 1;

export default function UploadPage({ defaults } = {}) {
  const toast = useToast();
  const { system } = useSession();
  const suggestions = useSuggestions();
  const presets = useLoad(() => get('/presets').catch(() => ({ presets: [] })), []);
  const [items, setItems] = useState([]);
  const [over, setOver] = useState(false);
  const [opts, setOpts] = useState({ folder: '', tags: [], access: 'public', preset: '', onDuplicate: '', ...(defaults || {}) });
  const [url, setUrl] = useState('');
  const running = useRef(0);
  const queue = useRef([]);
  const input = useRef(null);
  const maxBytes = system && system.limits ? system.limits.maxUploadBytes : 0;
  const media = (system && system.media) || {};
  const mediaOn = media.video || media.audio;

  const update = (id, changes) => setItems((list) => list.map((x) => (x.id === id ? { ...x, ...changes } : x)));

  const pump = () => {
    while (running.current < 3 && queue.current.length) {
      const job = queue.current.shift();
      running.current++;
      const f = new FormData();
      if (job.file) f.append('file', job.file);
      if (job.url) f.append('url', job.url);
      if (job.opts.folder) f.append('folder', job.opts.folder);
      if (job.opts.tags.length) f.append('tags', job.opts.tags.join(','));
      if (job.opts.access !== 'public') f.append('access', job.opts.access);
      if (job.opts.preset) f.append('preset', job.opts.preset);
      if (job.opts.onDuplicate) f.append('onDuplicate', job.opts.onDuplicate);
      update(job.id, { state: 'uploading' });
      // big videos / sounds go up in pieces (a dropped connection resumes); the rest in one request
      const send = job.resumable
        ? resumableUpload(
            job.file,
            Object.fromEntries([...f.entries()].filter(([k]) => k !== 'file')),
            { chunkBytes: media.chunkBytes, onProgress: (p) => update(job.id, { progress: p }) },
          )
        : upload('/upload', f, (p) => update(job.id, { progress: p }));
      send
        .then((r) => update(job.id, { state: 'done', progress: 1, result: r }))
        .catch((e) => update(job.id, { state: 'error', error: e.message }))
        .finally(() => {
          running.current--;
          pump();
        });
    }
  };

  const add = (files) => {
    const jobs = [];
    for (const file of files) {
      const job = { id: nextId++, file, name: file.name, size: file.size, opts: { ...opts }, state: 'waiting', progress: 0 };
      const isMedia = isMediaFile(file);
      if (isMedia && !mediaOn) {
        job.state = 'error';
        job.error = 'Videos and sounds are off on this server';
      } else if (isMedia && media.maxMediaBytes && file.size > media.maxMediaBytes) {
        job.state = 'error';
        job.error = `Larger than the ${media.maxMediaSize} limit for videos and sounds`;
      } else if (!isMedia && maxBytes && file.size > maxBytes) {
        job.state = 'error';
        job.error = `Larger than the ${system.limits.maxUploadSize} limit`;
      } else {
        job.resumable = isMedia && media.resumable && file.size > Math.min(maxBytes || Infinity, media.chunkBytes || Infinity);
        queue.current.push(job);
      }
      if (isMedia) job.kind = file.type.startsWith('audio/') ? 'audio' : 'video';
      if (file.type.startsWith('image/')) job.preview = URL.createObjectURL(file);
      jobs.push(job);
    }
    setItems((list) => [...jobs, ...list]);
    setTimeout(pump, 0);
  };

  const addUrl = (e) => {
    e.preventDefault();
    if (!url.trim()) return;
    const job = { id: nextId++, url: url.trim(), name: url.trim(), size: 0, opts: { ...opts }, state: 'waiting', progress: 0 };
    queue.current.push(job);
    setItems((list) => [job, ...list]);
    setUrl('');
    setTimeout(pump, 0);
  };

  // let go of the local previews when leaving
  useEffect(() => () => items.forEach((i) => i.preview && URL.revokeObjectURL(i.preview)), []); // eslint-disable-line react-hooks/exhaustive-deps

  const done = items.filter((i) => i.state === 'done').length;
  const failed = items.filter((i) => i.state === 'error').length;

  return (
    <>
      <PageHead
        title="Upload"
        subtitle={
          maxBytes
            ? `Pictures up to ${system.limits.maxUploadSize} · JPEG, PNG, WebP, AVIF, GIF${system.features.pdf ? ', PDF' : ''}` +
              (media.video ? ` · videos up to ${media.maxMediaSize} (MP4, MOV, WebM)` : '') +
              (media.audio ? ` · sounds (MP3, M4A, WAV, Ogg, FLAC)` : '')
            : ''
        }
      />
      <div className="grid-2">
        <Card title="Options for the next files">
          <div className="form">
            <Field label="Folder" hint="Empty = top level.">
              <input list="up-folders" value={opts.folder} onChange={(e) => setOpts({ ...opts, folder: e.target.value })} placeholder="avatars" />
              <datalist id="up-folders">
                {suggestions.folders.map((f) => (
                  <option key={f} value={f} />
                ))}
              </datalist>
            </Field>
            <Field label="Tags">
              <TagInput value={opts.tags} onChange={(tags) => setOpts({ ...opts, tags })} suggestions={suggestions.tags} />
            </Field>
            <div className="form-row">
              <Field label="Access">
                <select value={opts.access} onChange={(e) => setOpts({ ...opts, access: e.target.value })}>
                  <option value="public">Public</option>
                  <option value="private">Private (signed URLs only)</option>
                </select>
              </Field>
              <Field label="Same picture already there">
                <select value={opts.onDuplicate} onChange={(e) => setOpts({ ...opts, onDuplicate: e.target.value })}>
                  <option value="">Store it again</option>
                  <option value="reuse">Reuse the existing image</option>
                  <option value="reject">Refuse the upload</option>
                </select>
              </Field>
            </div>
            {presets.data && presets.data.presets.length > 0 && (
              <Field label="Preset" hint="A preset's folder, tags and limits win over the options above.">
                <select value={opts.preset} onChange={(e) => setOpts({ ...opts, preset: e.target.value })}>
                  <option value="">none</option>
                  {presets.data.presets.map((p) => (
                    <option key={p.name} value={p.name}>
                      {p.name}
                    </option>
                  ))}
                </select>
              </Field>
            )}
          </div>
        </Card>
        <div className="stack">
          <div
            className={'dropzone' + (over ? ' over' : '')}
            role="button"
            tabIndex={0}
            onClick={() => input.current.click()}
            onKeyDown={(e) => (e.key === 'Enter' || e.key === ' ') && input.current.click()}
            onDragOver={(e) => {
              e.preventDefault();
              setOver(true);
            }}
            onDragLeave={() => setOver(false)}
            onDrop={(e) => {
              e.preventDefault();
              setOver(false);
              add([...e.dataTransfer.files]);
            }}
          >
            <CloudUpload size={40} className="muted" aria-hidden="true" />
            <strong>{mediaOn ? 'Tap to choose photos or videos' : 'Tap to choose photos'}</strong>
            <span className="muted small">or drop files here · several at once</span>
            <input
              ref={input}
              type="file"
              multiple
              accept={'image/*,application/pdf' + (media.video ? ',video/*' : '') + (media.audio ? ',audio/*' : '')}
              hidden
              onChange={(e) => {
                add([...e.target.files]);
                e.target.value = '';
              }}
            />
          </div>
          {system && system.features.remoteUpload && (
            <form className="input-with-button" onSubmit={addUrl}>
              <input type="url" value={url} onChange={(e) => setUrl(e.target.value)} placeholder="…or paste an image URL" aria-label="Image URL" />
              <Button type="submit" icon={Link2}>
                Fetch
              </Button>
            </form>
          )}
        </div>
      </div>

      {items.length > 0 && (
        <Card
          title={`Uploads (${done} done${failed ? `, ${failed} failed` : ''})`}
          className="mt"
          actions={
            <Button small onClick={() => setItems((l) => l.filter((i) => i.state === 'uploading' || i.state === 'waiting'))}>
              Clear finished
            </Button>
          }
        >
          {items.map((i) => (
            <div className="upload-item" key={i.id}>
              {i.preview ? (
                <img className="mini" src={i.preview} alt="" />
              ) : i.kind ? (
                <span className="mini mini-icon">{i.kind === 'audio' ? <Music size={20} /> : <Film size={20} />}</span>
              ) : (
                <span className="mini" />
              )}
              <div style={{ minWidth: 0 }}>
                <p className="ellipsis">
                  {i.state === 'done' ? <Link to={'/images/' + encodeURIComponent(i.result.id)}>{i.result.id}</Link> : i.name}
                </p>
                <p className="muted tiny">
                  {i.size ? bytes(i.size) : 'from URL'}
                  {i.resumable && i.state !== 'done' && ' · in pieces (resumes if the connection drops)'}
                  {i.state === 'done' && i.result.duration > 0 && ` · ${duration(i.result.duration)}`}
                  {i.state === 'done' && i.result.moderation && i.result.moderation.status === 'pending' && ' · waiting for approval'}
                  {i.state === 'error' && <span className="field-error"> · {i.error}</span>}
                </p>
                <div className={'progress' + (i.state === 'done' ? ' ok' : i.state === 'error' ? ' bad' : '')}>
                  <span style={{ width: `${i.state === 'error' ? 100 : Math.round(i.progress * 100)}%` }} />
                </div>
              </div>
              {i.state === 'done' ? (
                <CheckCircle2 size={22} color="var(--ok)" aria-label="Done" />
              ) : i.state === 'error' ? (
                <XCircle size={22} color="var(--danger)" aria-label="Failed" />
              ) : (
                <span className="muted small">{i.state === 'waiting' ? 'waiting' : `${Math.round(i.progress * 100)}%`}</span>
              )}
            </div>
          ))}
        </Card>
      )}
    </>
  );
}
