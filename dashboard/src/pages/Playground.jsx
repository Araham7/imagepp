import { useEffect, useMemo, useState } from 'react';
import { useSearchParams } from 'react-router-dom';
import { AlertTriangle, Bookmark, CheckCircle2, ImageIcon } from 'lucide-react';
import { get, post, put } from '../api.js';
import { useSession } from '../session.jsx';
import { Button, Card, CopyButton, Field, Modal, PageHead, Spinner, Toggle, useLoad, useToast } from '../ui.jsx';
import { ImageThumb, isMedia, THUMB } from '../components.jsx';

const CROPS = ['', 'fill', 'fit', 'limit', 'thumb', 'pad', 'scale', 'crop', 'lfill', 'mfit'];
const GRAVITY = ['', 'auto', 'face', 'faces', 'center', 'north', 'south', 'east', 'west', 'north_east', 'north_west', 'south_east', 'south_west'];
const FORMATS = ['', 'auto', 'webp', 'avif', 'jpg', 'png', 'gif'];
const EFFECTS = [
  ['', 'none'],
  ['grayscale', 'Grayscale'],
  ['sepia', 'Sepia'],
  ['blur:300', 'Blur'],
  ['sharpen:100', 'Sharpen'],
  ['pixelate:12', 'Pixelate'],
  ['pixelate_faces:16', 'Pixelate faces'],
  ['blur_faces:600', 'Blur faces'],
  ['vignette:40', 'Vignette'],
  ['auto_contrast', 'Auto contrast'],
  ['negate', 'Negative'],
  ['saturation:60', 'More color'],
  ['brightness:20', 'Brighter'],
  ['contrast:30', 'More contrast'],
  ['trim', 'Trim edges'],
  ['improve', 'AI: auto enhance'],
  ['background_removal', 'AI: remove background'],
];

function build(o) {
  const a = [];
  if (o.w) a.push('w_' + o.w);
  if (o.h) a.push('h_' + o.h);
  if (o.c) a.push('c_' + o.c);
  if (o.g) a.push('g_' + o.g);
  if (o.r) a.push('r_' + o.r);
  if (o.a) a.push('a_' + o.a);
  if (o.f) a.push('f_' + o.f);
  if (o.q) a.push('q_' + o.q);
  if (o.dpr && o.dpr !== '1') a.push('dpr_' + o.dpr);
  const parts = [];
  if (a.length) parts.push(a.join(','));
  if (o.e) parts.push('e_' + o.e);
  return parts.join('/');
}

function Picker({ onPick, onClose }) {
  const [q, setQ] = useState('');
  const list = useLoad(() => get('/search', { q, limit: 30, thumb: THUMB }), [q]);
  return (
    <Modal title="Choose an image" onClose={onClose} wide>
      <input type="search" value={q} onChange={(e) => setQ(e.target.value)} placeholder="Search" aria-label="Search" style={{ marginBottom: '0.75rem' }} />
      {list.loading && !list.data && <Spinner />}
      <div className="media-grid">
        {list.data &&
          list.data.images.filter((img) => !isMedia(img)).map((img) => (
            <button key={img.id} type="button" className="tile" style={{ font: 'inherit', padding: 0, cursor: 'pointer', textAlign: 'left' }} onClick={() => onPick(img.id)}>
              <ImageThumb image={img} />
              <div className="tile-info">
                <span className="name">{img.id}</span>
              </div>
            </button>
          ))}
      </div>
    </Modal>
  );
}

export default function Playground() {
  const toast = useToast();
  const { can } = useSession();
  const [params, setParams] = useSearchParams();
  const [picking, setPicking] = useState(false);
  const [o, setO] = useState({ w: '600', h: '400', c: 'fill', g: 'auto', f: 'auto', q: '', r: '', a: '', e: '', dpr: '1' });
  const [raw, setRaw] = useState(null); // hand-edited string, overrides the controls
  const [check, setCheck] = useState(null);
  const [preview, setPreview] = useState('');
  const [signed, setSigned] = useState(false);
  const [signedUrl, setSignedUrl] = useState('');
  const [saving, setSaving] = useState(false);
  const [loadingImg, setLoadingImg] = useState(false);

  const latest = useLoad(() => (params.get('id') ? Promise.resolve(null) : get('/images', { limit: 1 })), []);
  const id = params.get('id') || (latest.data && latest.data.images[0] && latest.data.images[0].id) || '';
  const image = useLoad(() => (id ? get('/images/' + encodeURIComponent(id)) : Promise.resolve(null)), [id]);
  const tx = raw !== null ? raw : build(o);
  const set = (k, v) => {
    setRaw(null);
    setO((x) => ({ ...x, [k]: v }));
  };

  // check the string, then load a preview (signed, so private / pending images work too)
  useEffect(() => {
    if (!id) return undefined;
    const t = setTimeout(async () => {
      try {
        const c = tx ? await post('/transforms/validate', { transformation: tx }) : { ok: true, canonical: '' };
        setCheck(c);
        if (!c.ok) return;
        const s = await post('/sign/url', tx ? { id, transformation: tx, expiresIn: 600 } : { id, expiresIn: 600 });
        setLoadingImg(true);
        setPreview(s.url);
      } catch (e) {
        setCheck({ ok: false, errors: [{ message: e.message }] });
      }
    }, 450);
    return () => clearTimeout(t);
  }, [tx, id]);

  useEffect(() => {
    if (!signed || !id || (check && !check.ok)) return;
    post('/sign/url', tx ? { id, transformation: tx, expiresIn: 3600 * 24 * 7 } : { id, expiresIn: 3600 * 24 * 7 })
      .then((s) => setSignedUrl(s.url))
      .catch(() => setSignedUrl(''));
  }, [signed, tx, id, check]);

  const publicUrl = useMemo(() => {
    if (!image.data) return '';
    const base = image.data.url.replace(/\/img\/.*$/, '/img/');
    return base + (tx ? tx + '/' : '') + encodeURIComponent(id);
  }, [image.data, tx, id]);
  const isOpen = image.data && image.data.access !== 'private' && image.data.moderation.status === 'approved';

  return (
    <>
      <PageHead title="Transform playground" subtitle="Build an image URL with controls, see it at once, copy it." />
      <div className="play">
        <Card title="Settings">
          <div className="form">
            <div className="row">
              {image.data ? (
                <span className="grow ellipsis mono" title={id}>
                  {id}
                </span>
              ) : (
                <span className="grow muted">No image chosen</span>
              )}
              <Button small icon={ImageIcon} onClick={() => setPicking(true)}>
                Choose
              </Button>
            </div>
            <div className="form-row">
              <Field label="Width (px)">
                <input type="number" min="1" value={o.w} onChange={(e) => set('w', e.target.value)} />
              </Field>
              <Field label="Height (px)">
                <input type="number" min="1" value={o.h} onChange={(e) => set('h', e.target.value)} />
              </Field>
            </div>
            <div className="form-row">
              <Field label="Crop">
                <select value={o.c} onChange={(e) => set('c', e.target.value)}>
                  {CROPS.map((c) => (
                    <option key={c} value={c}>
                      {c || 'default'}
                    </option>
                  ))}
                </select>
              </Field>
              <Field label="Focus (gravity)">
                <select value={o.g} onChange={(e) => set('g', e.target.value)}>
                  {GRAVITY.map((g) => (
                    <option key={g} value={g}>
                      {g || 'default'}
                    </option>
                  ))}
                </select>
              </Field>
            </div>
            <div className="form-row">
              <Field label="Format">
                <select value={o.f} onChange={(e) => set('f', e.target.value)}>
                  {FORMATS.map((f) => (
                    <option key={f} value={f}>
                      {f || 'original'}
                    </option>
                  ))}
                </select>
              </Field>
              <Field label="Quality">
                <select value={o.q} onChange={(e) => set('q', e.target.value)}>
                  {['', 'auto', '90', '80', '70', '60', '40'].map((q) => (
                    <option key={q} value={q}>
                      {q || 'default'}
                    </option>
                  ))}
                </select>
              </Field>
            </div>
            <div className="form-row">
              <Field label="Rounded corners">
                <select value={o.r} onChange={(e) => set('r', e.target.value)}>
                  {['', '12', '24', '48', 'max'].map((r) => (
                    <option key={r} value={r}>
                      {r === 'max' ? 'circle' : r || 'none'}
                    </option>
                  ))}
                </select>
              </Field>
              <Field label="Rotate">
                <select value={o.a} onChange={(e) => set('a', e.target.value)}>
                  {['', '90', '180', '270', 'hflip', 'vflip'].map((a) => (
                    <option key={a} value={a}>
                      {a || 'none'}
                    </option>
                  ))}
                </select>
              </Field>
            </div>
            <div className="form-row">
              <Field label="Effect">
                <select value={o.e} onChange={(e) => set('e', e.target.value)}>
                  {EFFECTS.map(([v, l]) => (
                    <option key={v} value={v}>
                      {l}
                    </option>
                  ))}
                </select>
              </Field>
              <Field label="Pixel density">
                <select value={o.dpr} onChange={(e) => set('dpr', e.target.value)}>
                  {['1', '1.5', '2', '3'].map((d) => (
                    <option key={d} value={d}>
                      {d}×
                    </option>
                  ))}
                </select>
              </Field>
            </div>
            <Field label="Transformation" hint="Edit it by hand for anything the controls don't cover (layers l_…, text, t_name …).">
              <input className="tx-string" value={tx} onChange={(e) => setRaw(e.target.value)} autoCapitalize="off" spellCheck="false" />
            </Field>
            {check && (check.ok ? (
              <p className="row small" style={{ color: 'var(--ok)' }}>
                <CheckCircle2 size={16} aria-hidden="true" /> Valid
              </p>
            ) : (
              <p className="row small field-error">
                <AlertTriangle size={16} aria-hidden="true" /> {check.errors.map((e) => e.message).join('; ')}
              </p>
            ))}
            {can('admin') && (
              <Button icon={Bookmark} disabled={!tx || (check && !check.ok)} onClick={() => setSaving(true)}>
                Save as named transform
              </Button>
            )}
          </div>
        </Card>
        <div className="stack">
          <Card title="Preview">
            <div className="preview checker thumb" style={{ aspectRatio: 'auto', minHeight: 260 }}>
              {!id && <p className="muted">Upload an image first.</p>}
              {preview && (
                <img
                  src={preview}
                  alt="Preview"
                  onLoad={() => setLoadingImg(false)}
                  onError={() => setLoadingImg(false)}
                  style={{ opacity: loadingImg ? 0.5 : 1, transition: 'opacity .2s' }}
                />
              )}
            </div>
          </Card>
          <Card title="URL">
            <div className="stack">
              {isOpen ? (
                <div className="url-row">
                  <code title={publicUrl}>{publicUrl}</code>
                  <CopyButton text={publicUrl} />
                </div>
              ) : (
                <p className="muted small">This image is private or not approved: only a signed URL works.</p>
              )}
              <Toggle checked={signed || !isOpen} onChange={setSigned} label="Signed URL, valid 7 days" disabled={!isOpen} />
              {(signed || !isOpen) && signedUrl && (
                <div className="url-row">
                  <code title={signedUrl}>{signedUrl}</code>
                  <CopyButton text={signedUrl} />
                </div>
              )}
            </div>
          </Card>
        </div>
      </div>
      {picking && (
        <Picker
          onClose={() => setPicking(false)}
          onPick={(pid) => {
            setPicking(false);
            setParams({ id: pid }, { replace: true });
          }}
        />
      )}
      {saving && <SaveNamed tx={tx} onClose={() => setSaving(false)} onSaved={(n) => { setSaving(false); toast.ok(`Saved: use t_${n} in URLs`); }} />}
    </>
  );
}

function SaveNamed({ tx, onClose, onSaved }) {
  const toast = useToast();
  const [name, setName] = useState('');
  const [unsigned, setUnsigned] = useState(true);
  const [busy, setBusy] = useState(false);
  return (
    <Modal
      title="Save as named transform"
      onClose={onClose}
      footer={
        <>
          <Button onClick={onClose}>Cancel</Button>
          <Button
            kind="primary"
            busy={busy}
            disabled={!name}
            onClick={async () => {
              setBusy(true);
              try {
                await put('/transforms/' + encodeURIComponent(name), { transformation: tx, allowUnsigned: unsigned });
                onSaved(name);
              } catch (e) {
                toast.error(e);
              } finally {
                setBusy(false);
              }
            }}
          >
            Save
          </Button>
        </>
      }
    >
      <div className="form">
        <Field label="Name" hint="Letters, digits, - and _. Then /img/t_<name>/<id> works.">
          <input value={name} onChange={(e) => setName(e.target.value.trim())} autoCapitalize="off" placeholder="avatar" />
        </Field>
        <p className="mono small break">{tx}</p>
        <Toggle checked={unsigned} onChange={setUnsigned} label="Usable without a signature (when signed delivery is on)" />
      </div>
    </Modal>
  );
}
