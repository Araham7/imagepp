import { useEffect, useMemo, useState } from 'react';
import { Link, useNavigate, useParams } from 'react-router-dom';
import { ArrowLeft, Bot, Captions, Crop, Download, Globe, History, ListOrdered, Lock, Pencil, RefreshCw, Save, ShieldCheck, ShieldX, Star, Trash2, Upload, Wand2 } from 'lucide-react';
import { del, get, patch, post, put, upload } from '../api.js';
import { useLiveRefresh, useSession } from '../session.jsx';
import { Badge, Button, Card, CopyButton, ErrorBox, Field, Modal, PageHead, Spinner, TagInput, Toggle, useConfirm, useLoad, useToast } from '../ui.jsx';
import { ImageTile, isMedia, ModerationBadge, stillTransform } from '../components.jsx';
import { bytes, contextToText, dateTime, duration, textToContext } from '../util.js';
import { useSuggestions } from './Library.jsx';
import ImageEditorDialog from './ImageEditor.jsx';
import VideoPlayer from '../player/VideoPlayer.jsx';
import AudioPlayer from '../player/AudioPlayer.jsx';
import { chaptersFromLines, chaptersToLines } from '../player/vtt.js';

// a URL for a transformation of this image ('' = the original): plain when anyone may see it,
// signed (10 min, cached a little shorter) otherwise
function makeUrlFor(image) {
  const open = image.access !== 'private' && (!image.moderation || image.moderation.status === 'approved');
  const cache = new Map();
  return async (tx) => {
    if (open) return `/img/v${image.version}/${tx ? tx + '/' : ''}${encodeURIComponent(image.id)}`;
    const hit = cache.get(tx);
    if (hit && hit.until > Date.now()) return hit.url;
    const d = await post('/sign/url', tx ? { id: image.id, transformation: tx, expiresIn: 600 } : { id: image.id, expiresIn: 600 });
    cache.set(tx, { url: d.url, until: Date.now() + 540000 });
    return d.url;
  };
}

// a URL the browser may show: public + approved -> plain; otherwise signed for 10 minutes
function usePreview(image, transformation) {
  const [url, setUrl] = useState('');
  useEffect(() => {
    if (!image) return;
    let off = false;
    const open = image.access !== 'private' && (!image.moderation || image.moderation.status === 'approved');
    const tx = transformation === 'original' ? '' : transformation || 'w_1200,c_limit,f_auto';
    if (open) setUrl(`/img/v${image.version}/${tx ? tx + '/' : ''}${encodeURIComponent(image.id)}`);
    else
      post('/sign/url', tx ? { id: image.id, transformation: tx, expiresIn: 600 } : { id: image.id, expiresIn: 600 })
        .then((d) => !off && setUrl(d.url))
        .catch(() => !off && setUrl(''));
    return () => {
      off = true;
    };
  }, [image && image.id, image && image.version, image && image.access, image && image.moderation && image.moderation.status, transformation]);
  return url;
}

// ---- subtitles and chapters (0.24.0): WebVTT / SubRip files per language, one chapter list
function SubtitleDialog({ image, onClose, onSaved }) {
  const toast = useToast();
  const [file, setFile] = useState(null);
  const [lang, setLang] = useState('');
  const [label, setLabel] = useState('');
  const [trackId, setTrackId] = useState('');
  const [kind, setKind] = useState('subtitles');
  const [isDefault, setIsDefault] = useState(!(image.tracks || []).some((t) => t.kind !== 'chapters'));
  const [busy, setBusy] = useState(false);
  const id = (trackId || lang || 'subtitles').toLowerCase().replace(/[^a-z0-9_-]+/g, '-').replace(/^-+/, '').slice(0, 32) || 'subtitles';
  const save = async () => {
    if (!file) return toast.error('Pick a .vtt or .srt file');
    setBusy(true);
    try {
      const text = await file.text();
      await put(`/images/${encodeURIComponent(image.id)}/tracks/${encodeURIComponent(id)}`, { kind, lang, label, default: isDefault, text });
      toast.ok('Subtitles saved');
      onSaved();
    } catch (e) {
      toast.error(e);
    } finally {
      setBusy(false);
    }
  };
  return (
    <Modal
      title="Add subtitles"
      onClose={onClose}
      footer={
        <>
          <Button onClick={onClose}>Cancel</Button>
          <Button kind="primary" icon={Save} busy={busy} onClick={save} data-testid="subtitle-save">
            Save
          </Button>
        </>
      }
    >
      <div className="stack">
        <Field label="File" hint="WebVTT (.vtt) or SubRip (.srt), up to 512 KB">
          <input type="file" accept=".vtt,.srt,text/vtt,application/x-subrip" onChange={(e) => setFile(e.target.files[0] || null)} data-testid="subtitle-file" />
        </Field>
        <Field label="Language" hint="a tag like en, hi or pt-BR">
          <input value={lang} onChange={(e) => setLang(e.target.value.trim())} placeholder="en" data-testid="subtitle-lang" />
        </Field>
        <Field label="Name shown in the player">
          <input value={label} onChange={(e) => setLabel(e.target.value)} placeholder="English" data-testid="subtitle-label" />
        </Field>
        <Field label="Track name in the URL" hint={`/img/fl_subtitles:${id}/${image.id} (the same name replaces that track)`}>
          <input value={trackId} onChange={(e) => setTrackId(e.target.value)} placeholder={lang || 'en'} />
        </Field>
        <Field label="Kind">
          <select value={kind} onChange={(e) => setKind(e.target.value)}>
            <option value="subtitles">subtitles (the words spoken)</option>
            <option value="captions">captions (also sounds, for viewers who can't hear)</option>
          </select>
        </Field>
        <Toggle checked={isDefault} onChange={setIsDefault} label="Default (the one the CC button turns on first)" />
      </div>
    </Modal>
  );
}

function ChaptersDialog({ image, onClose, onSaved }) {
  const toast = useToast();
  const [text, setText] = useState('');
  const [loading, setLoading] = useState(true);
  const [busy, setBusy] = useState(false);
  const track = (image.tracks || []).find((t) => t.kind === 'chapters');
  useEffect(() => {
    let off = false;
    if (!track) {
      setText('0:00 Intro\n');
      setLoading(false);
      return undefined;
    }
    get(`/images/${encodeURIComponent(image.id)}/tracks/${encodeURIComponent(track.id)}`)
      .then((d) => !off && setText(chaptersToLines(d.chapters || [])))
      .catch((e) => !off && toast.error(e))
      .finally(() => !off && setLoading(false));
    return () => {
      off = true;
    };
  }, [image.id, track && track.id]); // eslint-disable-line react-hooks/exhaustive-deps
  const save = async () => {
    let chapters;
    try {
      chapters = chaptersFromLines(text);
    } catch (e) {
      return toast.error(e);
    }
    if (!chapters.length) return toast.error('Write at least one chapter, like "0:00 Intro"');
    setBusy(true);
    try {
      await put(`/images/${encodeURIComponent(image.id)}/tracks/${encodeURIComponent(track ? track.id : 'chapters')}`, { kind: 'chapters', chapters });
      toast.ok('Chapters saved');
      onSaved();
    } catch (e) {
      toast.error(e);
    } finally {
      setBusy(false);
    }
  };
  return (
    <Modal
      title="Chapters"
      onClose={onClose}
      footer={
        <>
          <Button onClick={onClose}>Cancel</Button>
          <Button kind="primary" icon={Save} busy={busy} disabled={loading} onClick={save} data-testid="chapters-save">
            Save
          </Button>
        </>
      }
    >
      <Field label="One chapter per line: its start, then its name" hint={`Like "1:30 The second part". Each chapter ends where the next one starts; the last at the end (${duration(image.duration)}).`}>
        <textarea rows={8} value={text} onChange={(e) => setText(e.target.value)} disabled={loading} spellCheck={false} data-testid="chapters-text" />
      </Field>
    </Modal>
  );
}

function TracksCard({ image, canWrite, onChanged }) {
  const toast = useToast();
  const confirm = useConfirm();
  const [dialog, setDialog] = useState('');
  const tracks = image.tracks || [];
  const subs = tracks.filter((t) => t.kind !== 'chapters');
  const chap = tracks.find((t) => t.kind === 'chapters');
  const path = (t) => `/images/${encodeURIComponent(image.id)}/tracks/${encodeURIComponent(t.id)}`;
  const remove = async (t) => {
    if (!(await confirm({ title: t.kind === 'chapters' ? 'Delete the chapters?' : `Delete the subtitles "${t.label || t.lang || t.id}"?`, confirm: 'Delete', danger: true }))) return;
    try {
      await del(path(t));
      toast.ok('Deleted');
      onChanged();
    } catch (e) {
      toast.error(e);
    }
  };
  const makeDefault = async (t) => {
    try {
      const full = await get(path(t));
      await put(path(t), { kind: t.kind, lang: t.lang, label: t.label, default: true, text: full.text });
      onChanged();
    } catch (e) {
      toast.error(e);
    }
  };
  return (
    <Card title="Subtitles and chapters">
      <div className="stack" data-testid="tracks-card">
        {subs.length === 0 && !chap && <p className="muted small">No subtitles or chapters yet. The player shows them, and so do sites through the URLs.</p>}
        <div className="tracks-list">
          {subs.map((t) => (
            <div key={t.id} className="track-row" data-testid={`track-${t.id}`}>
              <Captions size={16} aria-hidden="true" />
              <span className="grow">
                <b>{t.label || t.lang || t.id}</b> <span className="muted small">{[t.lang, t.kind === 'captions' && 'captions', `${t.cues} lines`].filter(Boolean).join(' · ')}</span>
                {t.default && <Badge tone="accent">default</Badge>}
              </span>
              {canWrite && !t.default && (
                <Button small icon={Star} onClick={() => makeDefault(t)}>
                  Default
                </Button>
              )}
              {canWrite && (
                <Button small kind="danger-ghost" icon={Trash2} onClick={() => remove(t)} aria-label={`Delete ${t.label || t.id}`}>
                  Delete
                </Button>
              )}
            </div>
          ))}
          {chap && (
            <div className="track-row" data-testid="track-chapters">
              <ListOrdered size={16} aria-hidden="true" />
              <span className="grow">
                <b>Chapters</b> <span className="muted small">{chap.cues}</span>
              </span>
              {canWrite && (
                <Button small icon={Pencil} onClick={() => setDialog('chapters')}>
                  Edit
                </Button>
              )}
              {canWrite && (
                <Button small kind="danger-ghost" icon={Trash2} onClick={() => remove(chap)} aria-label="Delete the chapters">
                  Delete
                </Button>
              )}
            </div>
          )}
        </div>
        {canWrite && (
          <div className="row">
            <Button small icon={Captions} onClick={() => setDialog('subtitles')} data-testid="add-subtitles">
              Add subtitles
            </Button>
            {!chap && (
              <Button small icon={ListOrdered} onClick={() => setDialog('chapters')} data-testid="add-chapters">
                Add chapters
              </Button>
            )}
          </div>
        )}
      </div>
      {dialog === 'subtitles' && (
        <SubtitleDialog image={image} onClose={() => setDialog('')} onSaved={() => { setDialog(''); onChanged(); }} />
      )}
      {dialog === 'chapters' && (
        <ChaptersDialog image={image} onClose={() => setDialog('')} onSaved={() => { setDialog(''); onChanged(); }} />
      )}
    </Card>
  );
}

function EditDialog({ image, onClose, onSaved }) {
  const toast = useToast();
  const suggestions = useSuggestions();
  const [folder, setFolder] = useState(image.folder || '');
  const [tags, setTags] = useState(image.tags || []);
  const [context, setContext] = useState(contextToText(image.context));
  const [busy, setBusy] = useState(false);
  const save = async () => {
    setBusy(true);
    try {
      const r = await patch('/images/' + encodeURIComponent(image.id), { folder, tags, context: textToContext(context) });
      toast.ok('Saved');
      onSaved(r);
    } catch (e) {
      toast.error(e);
    } finally {
      setBusy(false);
    }
  };
  return (
    <Modal
      title="Edit details"
      onClose={onClose}
      footer={
        <>
          <Button onClick={onClose}>Cancel</Button>
          <Button kind="primary" icon={Save} busy={busy} onClick={save}>
            Save
          </Button>
        </>
      }
    >
      <div className="form">
        <Field label="Folder" hint="Empty = top level.">
          <input list="edit-folders" value={folder} onChange={(e) => setFolder(e.target.value)} />
          <datalist id="edit-folders">
            {suggestions.folders.map((f) => (
              <option key={f} value={f} />
            ))}
          </datalist>
        </Field>
        <Field label="Tags" hint="Up to 30.">
          <TagInput value={tags} onChange={setTags} suggestions={suggestions.tags} />
        </Field>
        <Field label="Context" hint="One key=value per line, e.g. alt=Profile photo">
          <textarea value={context} onChange={(e) => setContext(e.target.value)} className="mono" />
        </Field>
      </div>
    </Modal>
  );
}

function RenameDialog({ image, onClose, onDone }) {
  const toast = useToast();
  const [id, setId] = useState(image.id);
  const [busy, setBusy] = useState(false);
  const go = async () => {
    setBusy(true);
    try {
      const r = await post('/images/' + encodeURIComponent(image.id) + '/rename', { id });
      toast.ok('Renamed');
      onDone(r);
    } catch (e) {
      toast.error(e);
    } finally {
      setBusy(false);
    }
  };
  return (
    <Modal
      title="Rename"
      onClose={onClose}
      footer={
        <>
          <Button onClick={onClose}>Cancel</Button>
          <Button kind="primary" busy={busy} onClick={go} disabled={!id || id === image.id}>
            Rename
          </Button>
        </>
      }
    >
      <Field label="New id" hint="Old URLs stop working. Letters, digits, - _ . / (folders are separate).">
        <input value={id} onChange={(e) => setId(e.target.value)} className="mono" autoCapitalize="off" />
      </Field>
    </Modal>
  );
}

// Stage 10d: what the AI found (tags with scores, the text in the picture, the moderation score)
export function AiCard({ image, ai, onChanged }) {
  const toast = useToast();
  const { can } = useSession();
  const [busy, setBusy] = useState(false);
  const a = image.analysis || null;
  const can2 = ai && (ai.tagging || ai.ocr || ai.moderation);
  if (!can2 && !a) return null;
  const run = async () => {
    setBusy(true);
    try {
      const r = await post(`/images/${encodeURIComponent(image.id)}/analyze`, {});
      toast.ok('Analysed');
      onChanged(r.image);
    } catch (e) {
      toast.error(e);
    } finally {
      setBusy(false);
    }
  };
  const added = new Set((a && a.addedTags) || []);
  const mod = a && a.moderation;
  return (
    <Card
      title="AI"
      actions={
        can('write') &&
        can2 && (
          <Button small icon={Bot} busy={busy} onClick={run}>
            {a ? 'Analyse again' : 'Analyse now'}
          </Button>
        )
      }
    >
      {!a && <p className="muted">Not analysed yet.</p>}
      {a && (
        <dl className="kv" data-testid="ai-card">
          {a.tags && (
            <>
              <dt>Found</dt>
              <dd>
                {a.tags.length ? (
                  <span className="chips">
                    {a.tags.map((t) => (
                      <span key={t.tag} className={'chip' + (added.has(t.tag) ? ' on' : '')} title={added.has(t.tag) ? 'Added as a tag' : 'Not added'}>
                        {t.tag} <span className="muted small">{Math.round(t.score * 100)}%</span>
                      </span>
                    ))}
                  </span>
                ) : (
                  <span className="muted">nothing sure enough</span>
                )}
              </dd>
            </>
          )}
          {a.text && (
            <>
              <dt>Text</dt>
              <dd>
                {a.text.words ? (
                  <div className="stack">
                    <pre className="ocr">{a.text.text}</pre>
                    <span className="row">
                      <span className="muted small">
                        {a.text.words} words · {Math.round(a.text.confidence)}% sure
                      </span>
                      <CopyButton text={a.text.text} />
                    </span>
                  </div>
                ) : (
                  <span className="muted">no text found</span>
                )}
              </dd>
            </>
          )}
          {mod && (
            <>
              <dt>Safety</dt>
              <dd>
                <span className="meter" aria-label={`Not-safe score ${Math.round(mod.score * 100)} of 100`}>
                  <span style={{ width: `${Math.max(2, Math.round(mod.score * 100))}%` }} className={mod.decision === 'approved' ? 'ok' : mod.decision === 'pending' ? 'warn' : 'bad'} />
                </span>{' '}
                <span className="small">
                  score {mod.score.toFixed(mod.score < 0.01 ? 4 : 2)} → <strong>{mod.decision}</strong>
                </span>
              </dd>
            </>
          )}
          {a.errors && a.errors.length > 0 && (
            <>
              <dt>Problems</dt>
              <dd className="small">{a.errors.join('; ')}</dd>
            </>
          )}
          <dt>When</dt>
          <dd className="muted small">
            {dateTime(a.at)} · version {a.version}
          </dd>
        </dl>
      )}
    </Card>
  );
}

function Versions({ image, onChanged }) {
  const toast = useToast();
  const confirm = useConfirm();
  const { can } = useSession();
  const v = useLoad(() => get(`/images/${encodeURIComponent(image.id)}/versions`), [image.id, image.version]);
  const [progress, setProgress] = useState(null);

  const replace = async (file) => {
    const f = new FormData();
    f.append('file', file);
    setProgress(0);
    try {
      const r = await upload(`/images/${encodeURIComponent(image.id)}`, f, setProgress, 'PUT');
      toast.ok(`Version ${r.version} uploaded`);
      onChanged(r);
    } catch (e) {
      toast.error(e);
    } finally {
      setProgress(null);
    }
  };

  return (
    <Card
      title="Versions"
      actions={
        can('write') && (
          <label className="btn small">
            <Upload size={16} aria-hidden="true" />
            <span>{progress !== null ? `${Math.round(progress * 100)}%` : (isMedia(image) ? 'Replace file' : 'Replace image')}</span>
            <input type="file" accept={image.kind === 'video' ? 'video/*' : image.kind === 'audio' ? 'audio/*' : 'image/*,application/pdf'} hidden onChange={(e) => e.target.files[0] && replace(e.target.files[0])} />
          </label>
        )
      }
    >
      {v.loading && !v.data && <Spinner />}
      <ErrorBox error={v.error} retry={v.reload} />
      {v.data && (
        <div className="list">
          {v.data.versions.map((x) => (
            <div className="list-item" key={x.version}>
              <History size={18} className="muted" aria-hidden="true" />
              <div className="grow">
                <p>
                  <strong>v{x.version}</strong> {x.current && <Badge tone="ok">current</Badge>}
                </p>
                <p className="muted small">
                  {x.width}×{x.height} · {x.format} · {bytes(x.bytes)} · {dateTime(x.createdAt)}
                </p>
              </div>
              {!x.current && can('write') && (
                <>
                  <Button
                    small
                    onClick={async () => {
                      try {
                        const r = await post(`/images/${encodeURIComponent(image.id)}/versions/${x.version}/restore`);
                        toast.ok(`v${x.version} is the current image again`);
                        onChanged(r);
                      } catch (e) {
                        toast.error(e);
                      }
                    }}
                  >
                    Restore
                  </Button>
                  <Button
                    small
                    kind="danger-ghost"
                    icon={Trash2}
                    aria-label={`Delete version ${x.version}`}
                    onClick={async () => {
                      if (!(await confirm({ title: `Delete v${x.version}?`, message: 'This old version is removed for good.', confirm: 'Delete', danger: true }))) return;
                      try {
                        await del(`/images/${encodeURIComponent(image.id)}/versions/${x.version}`);
                        toast.ok('Version deleted');
                        v.reload(true);
                      } catch (e) {
                        toast.error(e);
                      }
                    }}
                  />
                </>
              )}
            </div>
          ))}
        </div>
      )}
    </Card>
  );
}

export default function ImageDetail() {
  const { id } = useParams();
  const navigate = useNavigate();
  const toast = useToast();
  const confirm = useConfirm();
  const { can, system } = useSession();
  const img = useLoad(() => get('/images/' + encodeURIComponent(id)), [id]);
  const dups = useLoad(() => get(`/images/${encodeURIComponent(id)}/duplicates`).catch(() => null), [id]);
  const [dialog, setDialog] = useState(null);
  const [page, setPage] = useState(1);
  const image = img.data;
  // answers of other endpoints carry no "tracks": keep the ones we have (0.24.0)
  const setImage = (r) => img.setData(r && r.id && !r.tracks && image && image.tracks && r.id === image.id ? { ...r, tracks: image.tracks } : r);
  const pages = image && image.pages > 1 ? image.pages : 0;
  const media = isMedia(image);
  const preview = usePreview(
    image,
    pages ? `pg_${page},w_1200,c_limit,f_auto` : image && image.kind === 'video' ? 'w_1200,c_limit,f_jpg' : image && image.kind === 'audio' ? 'fl_waveform,w_1200,h_200,f_png' : null,
  );
  const original = usePreview(image, 'original');
  const urlFor = useMemo(() => (image ? makeUrlFor(image) : null), [image && image.id, image && image.version, image && image.access, image && image.moderation && image.moderation.status]); // eslint-disable-line react-hooks/exhaustive-deps

  useLiveRefresh(['image.', 'moderation.'], (e) => {
    if (e.data && e.data.id === id) img.reload(true);
  });

  if (img.error && img.error.status === 404)
    return (
      <>
        <PageHead title="Not found" />
        <p>
          There is no image <code>{id}</code> (maybe it is in the <Link to="/trash">trash</Link>).
        </p>
      </>
    );
  if (!image) return img.error ? <ErrorBox error={img.error} retry={img.reload} /> : <Spinner />;

  const status = image.moderation ? image.moderation.status : 'approved';
  const signed = system && system.delivery && system.delivery.signedDelivery !== 'off';
  const act = async (fn, okMsg) => {
    try {
      const r = await fn();
      if (okMsg) toast.ok(okMsg);
      if (r && r.id) setImage(r);
      else img.reload(true);
    } catch (e) {
      toast.error(e);
    }
  };
  const at = (tx) => image.url.replace('/img/', `/img/${tx}/`);
  const examples =
    image.kind === 'video'
      ? [
          ['Original (plays with Range requests)', image.url],
          ['This version (cached a year)', image.versionUrl],
          ['720p MP4', at('h_720,c_limit,f_mp4')],
          ['Small WebM, first 10 s', at('w_480,du_10,f_webm')],
          ['Poster JPEG at 2 s', at('so_2,w_800,f_jpg')],
          ['HLS stream (adaptive)', at('sp_hls')],
          ['Sound only (MP3)', at('f_mp3')],
        ]
      : image.kind === 'audio'
        ? [
            ['Original', image.url],
            ['This version (cached a year)', image.versionUrl],
            ['MP3 128 kbit/s', at('f_mp3,br_128k')],
            ['First 30 s (Opus)', at('du_30,f_opus')],
            ['Waveform PNG', at('fl_waveform,w_800,h_160,co_4f46e5')],
            ['Waveform as data (JSON, for players)', at('fl_waveform,f_json,w_800')],
          ]
        : [
            ['Original', image.url],
            ['This version (cached a year)', image.versionUrl],
            ['400 px wide WebP', image.url.replace('/img/', '/img/w_400,f_webp/')],
            ['Square avatar', image.url.replace('/img/', '/img/w_200,h_200,c_thumb,g_face,r_max,f_png/')],
          ];

  return (
    <>
      <PageHead
        title={<span className="break">{image.id}</span>}
        subtitle={image.folder ? `in ${image.folder}/` : 'top level'}
        actions={
          <Button icon={ArrowLeft} onClick={() => navigate(-1)}>
            Back
          </Button>
        }
      />
      <div className="detail">
        <div className="stack">
          <div className="preview checker thumb" style={{ aspectRatio: 'auto' }}>
            {image.kind === 'video' ? (
              <VideoPlayer key={image.id + ':' + image.version} image={image} urlFor={urlFor} poster={preview || undefined} />
            ) : image.kind === 'audio' ? (
              <AudioPlayer key={image.id + ':' + image.version} image={image} urlFor={urlFor} />
            ) : preview ? (
              <img src={preview} alt={(image.context && image.context.alt) || image.id} />
            ) : (
              <Spinner />
            )}
          </div>
          {pages > 0 && (
            <div className="row">
              <Button small disabled={page <= 1} onClick={() => setPage(page - 1)}>
                Previous {image.format === 'pdf' ? 'page' : 'frame'}
              </Button>
              <span className="muted small">
                {page} / {pages}
              </span>
              <Button small disabled={page >= pages} onClick={() => setPage(page + 1)}>
                Next
              </Button>
            </div>
          )}
          <div className="row">
            {can('write') && (
              <Button icon={Pencil} onClick={() => setDialog('edit')}>
                Edit details
              </Button>
            )}
            {can('write') && !pages && !media && image.format !== 'svg' && original && (
              <Button icon={Crop} onClick={() => setDialog('image')}>
                Edit image
              </Button>
            )}
            {can('write') && (
              <Button
                icon={image.access === 'private' ? Globe : Lock}
                onClick={() =>
                  act(
                    () => post(`/images/${encodeURIComponent(image.id)}/access`, { access: image.access === 'private' ? 'public' : 'private' }),
                    image.access === 'private' ? 'Now public' : 'Now private',
                  )
                }
              >
                Make {image.access === 'private' ? 'public' : 'private'}
              </Button>
            )}
            <Button icon={Wand2} onClick={() => navigate('/playground?id=' + encodeURIComponent(image.id))}>
              Playground
            </Button>
            {original && (
              <a className="btn" href={original} target="_blank" rel="noreferrer" download>
                <Download size={16} aria-hidden="true" />
                <span>Original</span>
              </a>
            )}
            {can('write') && <Button onClick={() => setDialog('rename')}>Rename</Button>}
            {can('write') && (
              <Button
                icon={RefreshCw}
                onClick={() => act(() => del(`/images/${encodeURIComponent(image.id)}/cache`), 'Cached renders cleared')}
              >
                Clear cache
              </Button>
            )}
            {can('write') && (
              <Button
                kind="danger-ghost"
                icon={Trash2}
                onClick={async () => {
                  if (!(await confirm({ title: 'Delete this image?', message: system && system.features.trash ? 'It goes to the trash; you can restore it.' : 'It is removed for good.', confirm: 'Delete', danger: true })))
                    return;
                  try {
                    await del('/images/' + encodeURIComponent(image.id));
                    toast.ok('Moved to the trash');
                    navigate('/library');
                  } catch (e) {
                    toast.error(e);
                  }
                }}
              >
                Delete
              </Button>
            )}
          </div>
        </div>

        <div className="stack">
          {status !== 'approved' && (
            <Card>
              <div className="row between">
                <span>
                  <ModerationBadge status={status} /> {status === 'pending' ? 'Waiting for approval: hidden from the public.' : 'Rejected: hidden from the public.'}
                  {image.moderation.reason && <span className="muted"> Reason: {image.moderation.reason}</span>}
                  {image.analysis && image.analysis.moderation && status === 'pending' && (
                    <span className="muted"> AI score {image.analysis.moderation.score.toFixed(2)}: a person decides.</span>
                  )}
                </span>
                {can('moderate') && (
                  <span className="row">
                    <Button small kind="primary" icon={ShieldCheck} onClick={() => act(() => post(`/images/${encodeURIComponent(image.id)}/approve`), 'Approved')}>
                      Approve
                    </Button>
                    {status === 'pending' && (
                      <Button small icon={ShieldX} onClick={() => act(() => post(`/images/${encodeURIComponent(image.id)}/reject`, {}), 'Rejected')}>
                        Reject
                      </Button>
                    )}
                  </span>
                )}
              </div>
            </Card>
          )}
          <Card title="Details">
            <dl className="kv">
              <dt>Size</dt>
              <dd>
                {image.kind === 'audio' ? '' : `${image.width}×${image.height} px · `}
                {bytes(image.bytes)}
              </dd>
              {media && image.media && (
                <>
                  <dt>Length</dt>
                  <dd>
                    {duration(image.duration)}
                    {image.media.fps > 0 && ` · ${Math.round(image.media.fps * 100) / 100} fps`}
                    {image.media.rotation ? ` · turned ${image.media.rotation}°` : ''}
                  </dd>
                  <dt>Codecs</dt>
                  <dd>
                    {[image.media.videoCodec, image.media.audioCodec && `${image.media.audioCodec}${image.media.audioChannels ? ` (${image.media.audioChannels} ch)` : ''}`]
                      .filter(Boolean)
                      .join(' + ') || '—'}
                  </dd>
                </>
              )}
              <dt>Format</dt>
              <dd>
                {image.format} {image.animated && <Badge>{image.pages} frames</Badge>} {image.format === 'pdf' && <Badge>{image.pages} pages</Badge>}
              </dd>
              <dt>Access</dt>
              <dd>{image.access === 'private' ? <Badge tone="accent">private</Badge> : 'public'}</dd>
              <dt>Version</dt>
              <dd>v{image.version}</dd>
              <dt>Tags</dt>
              <dd>
                {image.tags.length ? (
                  <span className="chips">
                    {image.tags.map((t) => (
                      <Link key={t} className="chip plain" to={'/library?tag=' + encodeURIComponent(t)}>
                        {t}
                      </Link>
                    ))}
                  </span>
                ) : (
                  <span className="muted">none</span>
                )}
              </dd>
              {Object.entries(image.context || {}).map(([k, v]) => (
                <div key={k} style={{ display: 'contents' }}>
                  <dt>{k}</dt>
                  <dd>{v}</dd>
                </div>
              ))}
              <dt>Uploaded as</dt>
              <dd className="break">{image.originalName || '—'}</dd>
              <dt>Created</dt>
              <dd>{dateTime(image.createdAt)}</dd>
              <dt>Changed</dt>
              <dd>{dateTime(image.updatedAt)}</dd>
            </dl>
          </Card>
          <Card title="URLs">
            {image.access === 'private' || signed ? (
              <p className="muted small">This image needs a signed URL (make one in the Playground). Plain URLs answer 401.</p>
            ) : null}
            <div className="stack">
              {examples.map(([label, url]) => (
                <div key={label}>
                  <p className="muted small">{label}</p>
                  <div className="url-row">
                    <code title={url}>{url}</code>
                    <CopyButton text={url} />
                  </div>
                </div>
              ))}
            </div>
          </Card>
          {media && <TracksCard image={image} canWrite={can('write')} onChanged={() => img.reload(true)} />}
          <AiCard image={image} ai={system && system.ai} onChanged={(r) => (r && r.id ? setImage(r) : img.reload(true))} />
          <Versions image={image} onChanged={(r) => (r && r.id ? setImage(r) : img.reload(true))} />
          {dups.data && dups.data.duplicates && dups.data.duplicates.length > 0 && (
            <Card title={`Same picture (${dups.data.duplicates.length})`}>
              <div className="media-grid">
                {dups.data.duplicates.map((d) => (
                  <ImageTile key={d.id} image={{ ...d, thumbnailUrl: d.access !== 'private' ? d.url.replace('/img/', `/img/v${d.version}/${stillTransform(d)}/`) : null }} />
                ))}
              </div>
            </Card>
          )}
        </div>
      </div>
      {dialog === 'image' && (
        <ImageEditorDialog
          image={image}
          source={original}
          ai={(system && system.ai) || {}}
          onClose={() => setDialog(null)}
          onSaved={(r) => {
            setDialog(null);
            setImage(r);
            toast.ok(`Saved as version ${r.version}`);
          }}
        />
      )}
      {dialog === 'edit' && (
        <EditDialog
          image={image}
          onClose={() => setDialog(null)}
          onSaved={(r) => {
            setDialog(null);
            setImage(r);
          }}
        />
      )}
      {dialog === 'rename' && (
        <RenameDialog
          image={image}
          onClose={() => setDialog(null)}
          onDone={(r) => {
            setDialog(null);
            navigate('/images/' + encodeURIComponent(r.id), { replace: true });
          }}
        />
      )}
    </>
  );
}
