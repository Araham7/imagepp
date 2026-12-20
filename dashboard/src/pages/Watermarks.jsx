import { useEffect, useState } from 'react';
import { Droplets, Pencil, Plus, Trash2 } from 'lucide-react';
import { del, get, post, put } from '../api.js';
import { Badge, Button, Card, Empty, ErrorBox, Field, Modal, PageHead, Spinner, TagInput, Toggle, useConfirm, useLoad, useToast } from '../ui.jsx';

const POS = ['south_east', 'south_west', 'north_east', 'north_west', 'south', 'north', 'center', 'east', 'west'];

function parseLayer(layer) {
  const o = { logo: '', g: 'south_east', o: '60', w: '0.2', m: '0.03', raw: layer || '' };
  for (const part of String(layer || '').split(',')) {
    if (part.startsWith('l_')) o.logo = part.slice(2);
    else if (part.startsWith('g_')) o.g = part.slice(2);
    else if (part.startsWith('o_')) o.o = part.slice(2);
    else if (part.startsWith('w_')) o.w = part.slice(2);
    else if (part.startsWith('x_')) o.m = part.slice(2);
  }
  return o;
}
const buildLayer = (o) => `l_${o.logo},g_${o.g},o_${o.o},w_${o.w},x_${o.m},y_${o.m}`;

function Preview({ layer, sample, logo }) {
  const [url, setUrl] = useState('');
  const [broken, setBroken] = useState(false);
  useEffect(() => {
    setBroken(false);
    if (!sample || !logo || !layer) {
      setUrl('');
      return undefined;
    }
    const t = setTimeout(() => {
      post('/sign/url', { id: sample, transformation: `w_600,c_limit/${layer}`, expiresIn: 600 })
        .then((d) => setUrl(d.url))
        .catch(() => setUrl(''));
    }, 400);
    return () => clearTimeout(t);
  }, [layer, sample, logo]);
  if (!sample) return null;
  return (
    <div className="preview checker thumb" style={{ aspectRatio: 'auto', minHeight: 160 }}>
      {url && !broken ? (
        <img src={url} alt="Watermark preview" onError={() => setBroken(true)} style={{ maxHeight: 280 }} />
      ) : (
        <span className="muted small">{!logo ? 'Choose the logo to see a preview' : broken ? 'No preview: is the logo id right?' : 'Preview'}</span>
      )}
    </div>
  );
}

function WatermarkDialog({ wm, onClose, onSaved, images }) {
  const toast = useToast();
  const [name, setName] = useState(wm ? wm.name : '');
  const [o, setO] = useState(parseLayer(wm ? wm.layer : ''));
  const [raw, setRaw] = useState(null);
  const [folders, setFolders] = useState(wm ? wm.folders : []);
  const [tags, setTags] = useState(wm ? wm.tags : []);
  const [all, setAll] = useState(wm ? wm.all : false);
  const [enabled, setEnabled] = useState(wm ? wm.enabled : true);
  const [busy, setBusy] = useState(false);
  const layer = raw !== null ? raw : buildLayer(o);
  const set = (k, v) => {
    setRaw(null);
    setO((x) => ({ ...x, [k]: v }));
  };
  const sample = images.find((i) => i !== o.logo) || '';

  return (
    <Modal
      title={wm ? `Watermark ${wm.name}` : 'New watermark'}
      onClose={onClose}
      wide
      footer={
        <>
          <Button onClick={onClose}>Cancel</Button>
          <Button
            kind="primary"
            busy={busy}
            disabled={!name || !o.logo || (!all && !folders.length && !tags.length)}
            onClick={async () => {
              setBusy(true);
              try {
                await put('/watermarks/' + encodeURIComponent(name), { layer, folders, tags, all, enabled });
                toast.ok(`Watermark ${name} saved`);
                onSaved();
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
        <div className="form-row">
          <Field label="Name">
            <input value={name} onChange={(e) => setName(e.target.value.trim())} disabled={!!wm} autoCapitalize="off" placeholder="shop" />
          </Field>
          <Field label="Logo (an image id)" hint="Upload your logo first, e.g. as brand-logo.">
            <input list="wm-images" value={o.logo} onChange={(e) => set('logo', e.target.value.trim())} autoCapitalize="off" />
            <datalist id="wm-images">
              {images.map((i) => (
                <option key={i} value={i} />
              ))}
            </datalist>
          </Field>
        </div>
        <div className="form-row">
          <Field label="Position">
            <select value={o.g} onChange={(e) => set('g', e.target.value)}>
              {POS.map((p) => (
                <option key={p} value={p}>
                  {p.replace('_', ' ')}
                </option>
              ))}
            </select>
          </Field>
          <Field label={`Opacity: ${o.o}%`}>
            <input type="range" min="10" max="100" step="5" value={o.o} onChange={(e) => set('o', e.target.value)} />
          </Field>
        </div>
        <div className="form-row">
          <Field label={`Size: ${Math.round(Number(o.w) * 100)}% of the width`}>
            <input type="range" min="0.05" max="0.6" step="0.01" value={o.w} onChange={(e) => set('w', e.target.value)} />
          </Field>
          <Field label={`Margin: ${Math.round(Number(o.m) * 100)}%`}>
            <input type="range" min="0" max="0.1" step="0.01" value={o.m} onChange={(e) => set('m', e.target.value)} />
          </Field>
        </div>
        <Field label="Layer" hint="Edit by hand for text layers etc.">
          <input className="tx-string" value={layer} onChange={(e) => setRaw(e.target.value)} />
        </Field>
        <Preview layer={layer} sample={sample} logo={o.logo} />
        <p className="field-label">Which images get it</p>
        {!all && !folders.length && !tags.length && <p className="field-hint">Choose every image, or at least one folder or tag.</p>}
        <Toggle checked={all} onChange={setAll} label="Every image" />
        {!all && (
          <div className="form-row">
            <Field label="Folders" hint="Sub-folders too.">
              <TagInput value={folders} onChange={setFolders} placeholder="products" />
            </Field>
            <Field label="Tags">
              <TagInput value={tags} onChange={setTags} placeholder="shop" />
            </Field>
          </div>
        )}
        <Toggle checked={enabled} onChange={setEnabled} label="On" />
      </div>
    </Modal>
  );
}

export default function Watermarks() {
  const toast = useToast();
  const confirm = useConfirm();
  const list = useLoad(() => get('/watermarks'), []);
  const imgs = useLoad(() => get('/images', { limit: 100 }).then((d) => d.images.map((i) => i.id)), []);
  const [editing, setEditing] = useState(null);
  const save = async (w, changes) => {
    try {
      await put('/watermarks/' + encodeURIComponent(w.name), { layer: w.layer, folders: w.folders, tags: w.tags, all: w.all, enabled: w.enabled, ...changes });
      list.reload(true);
    } catch (e) {
      toast.error(e);
    }
  };
  return (
    <>
      <PageHead
        title="Watermarks"
        subtitle="Put a logo on every matching image, on every URL. Nobody gets the clean picture by editing a URL."
        actions={
          <Button kind="primary" icon={Plus} onClick={() => setEditing({})}>
            New watermark
          </Button>
        }
      />
      <ErrorBox error={list.error} retry={list.reload} />
      {list.loading && !list.data && <Spinner />}
      {list.data && list.data.watermarks.length === 0 && (
        <Empty icon={Droplets} title="No watermarks">
          Upload your logo, then add a watermark for a folder or a tag.
        </Empty>
      )}
      {list.data && list.data.watermarks.length > 0 && (
        <Card>
          <div className="list">
            {list.data.watermarks.map((w) => (
              <div className="list-item" key={w.name}>
                <div className="grow" style={{ minWidth: 0 }}>
                  <p>
                    <strong>{w.name}</strong> {w.enabled ? <Badge tone="ok">on</Badge> : <Badge>off</Badge>}
                  </p>
                  <p className="muted small">
                    {w.all ? 'every image' : [w.folders.length ? 'folders ' + w.folders.join(', ') : '', w.tags.length ? 'tags ' + w.tags.join(', ') : ''].filter(Boolean).join(' · ') || 'no images yet'}
                  </p>
                  <p className="muted tiny mono break">{w.layer}</p>
                </div>
                <Toggle checked={w.enabled} onChange={(v) => save(w, { enabled: v })} label="" />
                <Button small icon={Pencil} aria-label={'Edit ' + w.name} onClick={() => setEditing(w)} />
                <Button
                  small
                  kind="danger-ghost"
                  icon={Trash2}
                  aria-label={'Delete ' + w.name}
                  onClick={async () => {
                    if (!(await confirm({ title: `Delete watermark ${w.name}?`, message: 'Images are delivered without it from now on.', confirm: 'Delete', danger: true }))) return;
                    try {
                      await del('/watermarks/' + encodeURIComponent(w.name));
                      toast.ok('Deleted');
                      list.reload(true);
                    } catch (e) {
                      toast.error(e);
                    }
                  }}
                />
              </div>
            ))}
          </div>
        </Card>
      )}
      {editing && (
        <WatermarkDialog
          wm={editing.name ? editing : null}
          images={imgs.data || []}
          onClose={() => setEditing(null)}
          onSaved={() => {
            setEditing(null);
            list.reload(true);
          }}
        />
      )}
    </>
  );
}
