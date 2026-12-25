// The Media Library widget (opened by /admin/media-library.js on another site, in a popup).
// The user picks files; they go back to the site with postMessage, only to an origin listed in
// EMBED_ORIGINS. Private files (or SIGNED_DELIVERY) get signed URLs.
import { useEffect, useMemo, useState } from 'react';
import { Check, CloudUpload, Images, X } from 'lucide-react';
import { get, post } from '../api.js';
import { ImageTile, THUMB } from '../components.jsx';
import { useSession } from '../session.jsx';
import { Button, Empty, ErrorBox, Field, Pager, Spinner, useLoad, useToast } from '../ui.jsx';
import UploadPage from './Upload.jsx';

const LIMIT = 40;
const KINDS = { image: 'pictures', video: 'videos', audio: 'sounds' };

function readParams() {
  const p = new URLSearchParams(window.location.search);
  const kind = p.get('kind') || '';
  return {
    origin: p.get('origin') || '',
    inline: p.get('mode') === 'inline',
    multiple: p.get('multiple') === '1',
    kind: KINDS[kind] ? kind : '',
    folder: p.get('folder') || '',
    transformation: p.get('transformation') || '',
    videoTransformation: p.get('videoTransformation') || '',
    audioTransformation: p.get('audioTransformation') || '',
    max: Math.max(1, Math.min(100, Number(p.get('max')) || 100)),
  };
}

// the URLs a site gets for one file
async function assetOf(image, opts, signedDelivery) {
  const open = image.access !== 'private' && (!image.moderation || image.moderation.status === 'approved') && !signedDelivery;
  const sign = (transformation) =>
    post('/sign/url', transformation ? { id: image.id, transformation, expiresIn: 86400 } : { id: image.id, expiresIn: 86400 }).then((d) => d.url);
  const abs = (u) => (u ? new URL(u, window.location.origin).href : null);
  const tx = image.kind === 'video' ? opts.videoTransformation : image.kind === 'audio' ? opts.audioTransformation : opts.transformation;
  const a = {
    id: image.id,
    kind: image.kind || 'image',
    format: image.format,
    width: image.width,
    height: image.height,
    duration: image.duration || 0,
    bytes: image.bytes,
    version: image.version,
    folder: image.folder,
    tags: image.tags,
    context: image.context,
    access: image.access,
    originalName: image.originalName,
    url: abs(image.url),
    versionUrl: abs(image.versionUrl),
    thumbnailUrl: abs(image.thumbnailUrl),
  };
  a.secureUrl = open ? a.versionUrl : abs(await sign(''));
  if (tx) a.derivedUrl = open ? abs(image.url.replace('/img/', `/img/${tx}/`)) : abs(await sign(tx));
  // 0.24.0: a video / sound also brings its subtitles, chapters and waveform data (signed like the rest)
  if (image.kind === 'video' || image.kind === 'audio') {
    const urlOf = async (t) => (open ? abs(image.url.replace('/img/', `/img/${t}/`)) : abs(await sign(t)));
    let tracks = [];
    try {
      tracks = (await get(`/images/${encodeURIComponent(image.id)}/tracks`)).tracks || [];
    } catch {
      tracks = [];
    }
    a.subtitles = [];
    for (const t of tracks)
      if (t.kind !== 'chapters')
        a.subtitles.push({ id: t.id, kind: t.kind, lang: t.lang, label: t.label, default: !!t.default, url: await urlOf(`fl_subtitles:${t.id}`) });
    if (tracks.some((t) => t.kind === 'chapters')) {
      a.chaptersUrl = await urlOf('fl_chapters');
      a.chaptersJsonUrl = await urlOf('fl_chapters,f_json');
    }
    if (image.kind === 'audio' || (image.media && image.media.audioCodec)) a.waveformUrl = await urlOf('fl_waveform,f_json');
  }
  return a;
}

export default function Embed() {
  const toast = useToast();
  const { system, can } = useSession();
  const opts = useMemo(readParams, []);
  const [tab, setTab] = useState('library');
  const [q, setQ] = useState('');
  const [query, setQuery] = useState('');
  const [folder, setFolder] = useState(opts.folder);
  const [kind, setKind] = useState(opts.kind);
  const [offset, setOffset] = useState(0);
  const [picked, setPicked] = useState([]);  // the image objects, in the order picked
  const [sending, setSending] = useState(false);

  useEffect(() => {
    const t = setTimeout(() => {
      setQuery(q);
      setOffset(0);
    }, 300);
    return () => clearTimeout(t);
  }, [q]);

  const embed = system && system.embed;
  // popup: answers window.opener; inline (an iframe): answers the page around it
  const target = opts.inline ? (window.parent !== window ? window.parent : null) : window.opener;
  const allowed = embed && embed.origins.includes(opts.origin) && !!target;
  const close = () => {
    if (opts.inline) target && target.postMessage({ type: 'imagepp:close' }, opts.origin);
    else window.close();
  };
  const list = useLoad(
    () =>
      allowed
        ? get('/search', { q: query, folder: folder || undefined, recursive: folder ? true : undefined, kind, offset, limit: LIMIT, thumb: THUMB })
        : Promise.resolve(null),
    [allowed, query, folder, kind, offset],
  );

  if (!system) return <Spinner label="Loading" />;
  if (!allowed)
    return (
      <div className="embed">
        <Empty icon={X} title="This site may not use the media library">
          {!target
            ? 'Open the media library from the site that uses it.'
            : `${opts.origin || 'The site'} is not in EMBED_ORIGINS on this server. An admin can add it there.`}
        </Empty>
      </div>
    );

  const toggle = (image) =>
    setPicked((list) => {
      if (list.some((x) => x.id === image.id)) return list.filter((x) => x.id !== image.id);
      if (!opts.multiple) return [image];
      return list.length >= opts.max ? list : [...list, image];
    });

  const send = async (images) => {
    setSending(true);
    try {
      const assets = [];
      for (const image of images) assets.push(await assetOf(image, opts, system.delivery && system.delivery.signedDelivery !== 'off'));
      target.postMessage({ type: 'imagepp:select', assets }, opts.origin);
      close();
      setSending(false);
      setPicked([]);
    } catch (e) {
      toast.error(e);
      setSending(false);
    }
  };

  const images = list.data ? list.data.images : [];

  return (
    <div className="embed">
      <header className="embed-head">
        <div className="row">
          <Button small kind={tab === 'library' ? 'primary' : 'plain'} icon={Images} onClick={() => setTab('library')}>
            Library
          </Button>
          {can('upload') && (
            <Button small kind={tab === 'upload' ? 'primary' : 'plain'} icon={CloudUpload} onClick={() => setTab('upload')}>
              Upload
            </Button>
          )}
        </div>
        <div className="row">
          <Button small onClick={close}>
            Cancel
          </Button>
          <Button small kind="primary" icon={Check} busy={sending} disabled={!picked.length} onClick={() => send(picked)} data-testid="embed-insert">
            {picked.length > 1 ? `Insert ${picked.length}` : 'Insert'}
          </Button>
        </div>
      </header>

      {tab === 'upload' ? (
        <div className="embed-body">
          <p className="muted small">Uploaded files show up in the library; pick them there.</p>
          <UploadPage defaults={{ folder: opts.folder }} />
        </div>
      ) : (
        <div className="embed-body">
          <div className="form-row">
            <Field label="Search">
              <input type="search" value={q} onChange={(e) => setQ(e.target.value)} placeholder="name or id" data-testid="embed-search" />
            </Field>
            <Field label="Folder" hint="with its sub-folders">
              <input
                value={folder}
                onChange={(e) => {
                  setFolder(e.target.value);
                  setOffset(0);
                }}
                placeholder="all"
              />
            </Field>
            {!opts.kind && (
              <Field label="Kind">
                <select
                  value={kind}
                  onChange={(e) => {
                    setKind(e.target.value);
                    setOffset(0);
                  }}
                >
                  <option value="">any</option>
                  {Object.entries(KINDS).map(([k, label]) => (
                    <option key={k} value={k}>
                      {label}
                    </option>
                  ))}
                </select>
              </Field>
            )}
          </div>
          {list.error && <ErrorBox error={list.error} retry={list.reload} />}
          {list.loading && !list.data && <Spinner />}
          {list.data && images.length === 0 && <Empty icon={Images} title="Nothing here">Try another search or folder.</Empty>}
          <div className="media-grid">
            {images.map((img) => (
              <ImageTile key={img.id} image={img} selecting selected={picked.some((x) => x.id === img.id)} onToggle={() => toggle(img)} />
            ))}
          </div>
          {list.data && <Pager offset={offset} limit={LIMIT} total={list.data.total} onChange={setOffset} />}
          {picked.length > 0 && (
            <p className="muted small mt">
              Picked: {picked.map((x) => x.id).join(', ')}
              {opts.multiple && opts.max < 100 ? ` (at most ${opts.max})` : ''}
            </p>
          )}
        </div>
      )}
    </div>
  );
}

