import { useState } from 'react';
import { Pencil, Plus, SlidersHorizontal, Trash2, Wand2 } from 'lucide-react';
import { del, get, put } from '../api.js';
import { useSession } from '../session.jsx';
import { Badge, Button, Card, CopyButton, Empty, ErrorBox, Field, Modal, PageHead, Spinner, TagInput, Toggle, useConfirm, useLoad, useToast } from '../ui.jsx';
import { bytes, splitTags } from '../util.js';

const FORMATS = ['jpeg', 'png', 'webp', 'avif', 'gif', 'pdf', 'heif', 'tiff', 'svg'];

function PresetDialog({ preset, onClose, onSaved }) {
  const toast = useToast();
  const isNew = !preset;
  const p = preset || {};
  const [name, setName] = useState(p.name || '');
  const [folder, setFolder] = useState(p.folder || '');
  const [tags, setTags] = useState(p.tags || []);
  const [transformation, setTransformation] = useState(p.transformation || '');
  const [eager, setEager] = useState((p.eager || []).join('\n'));
  const [formats, setFormats] = useState(p.allowedFormats || []);
  const [maxMb, setMaxMb] = useState(p.maxBytes ? String(p.maxBytes / 1e6) : '');
  const [access, setAccess] = useState(p.access || '');
  const [onDuplicate, setOnDuplicate] = useState(p.onDuplicate || '');
  const [moderation, setModeration] = useState(p.moderation || '');
  const [unsigned, setUnsigned] = useState(!!p.unsigned);
  const [busy, setBusy] = useState(false);

  const save = async () => {
    const body = { folder, tags, unsigned };
    if (transformation) body.transformation = transformation;
    const e = eager.split(/[\n|]+/).map((x) => x.trim()).filter(Boolean);
    if (e.length) body.eager = e;
    if (formats.length) body.allowedFormats = formats;
    if (maxMb) body.maxBytes = Math.round(Number(maxMb) * 1e6);
    if (access) body.access = access;
    if (onDuplicate) body.onDuplicate = onDuplicate;
    if (moderation) body.moderation = moderation;
    setBusy(true);
    try {
      await put('/presets/' + encodeURIComponent(name), body);
      toast.ok(`Preset ${name} saved`);
      onSaved();
    } catch (err) {
      toast.error(err);
    } finally {
      setBusy(false);
    }
  };

  return (
    <Modal
      title={isNew ? 'New upload preset' : `Preset ${p.name}`}
      onClose={onClose}
      wide
      footer={
        <>
          <Button onClick={onClose}>Cancel</Button>
          <Button kind="primary" busy={busy} disabled={!name} onClick={save}>
            Save
          </Button>
        </>
      }
    >
      <div className="form">
        <div className="form-row">
          <Field label="Name" hint="Used as preset=<name> in uploads.">
            <input value={name} onChange={(e) => setName(e.target.value.trim())} disabled={!isNew} autoCapitalize="off" placeholder="signup" />
          </Field>
          <Field label="Folder">
            <input value={folder} onChange={(e) => setFolder(e.target.value)} placeholder="avatars" />
          </Field>
        </div>
        <Field label="Tags">
          <TagInput value={tags} onChange={setTags} />
        </Field>
        <div className="form-row">
          <Field label="Change before storing" hint="e.g. w_1024,h_1024,c_fit shrinks big phone photos.">
            <input className="tx-string" value={transformation} onChange={(e) => setTransformation(e.target.value)} placeholder="w_1024,h_1024,c_fit" />
          </Field>
          <Field label="Render right after upload (eager)" hint="One per line, e.g. t_avatar">
            <textarea className="tx-string" value={eager} onChange={(e) => setEager(e.target.value)} style={{ minHeight: 42 }} />
          </Field>
        </div>
        <Field label="Allowed formats" hint="None ticked = every format the server takes.">
          <div className="checks">
            {FORMATS.map((f) => (
              <label key={f}>
                <input type="checkbox" checked={formats.includes(f)} onChange={(e) => setFormats(e.target.checked ? [...formats, f] : formats.filter((x) => x !== f))} />
                {f}
              </label>
            ))}
          </div>
        </Field>
        <div className="form-row">
          <Field label="Largest file (MB)">
            <input type="number" min="0" step="0.1" value={maxMb} onChange={(e) => setMaxMb(e.target.value)} placeholder="server limit" />
          </Field>
          <Field label="Access">
            <select value={access} onChange={(e) => setAccess(e.target.value)}>
              <option value="">as uploaded (public)</option>
              <option value="private">private</option>
            </select>
          </Field>
        </div>
        <div className="form-row">
          <Field label="Same picture already there">
            <select value={onDuplicate} onChange={(e) => setOnDuplicate(e.target.value)}>
              <option value="">store it again</option>
              <option value="reuse">reuse the existing image</option>
              <option value="reject">refuse</option>
            </select>
          </Field>
          <Field label="Moderation">
            <select value={moderation} onChange={(e) => setModeration(e.target.value)}>
              <option value="">server setting</option>
              <option value="manual">always wait for approval</option>
              <option value="none">never (trusted)</option>
            </select>
          </Field>
        </div>
        <Toggle checked={unsigned} onChange={setUnsigned} label="Unsigned: anyone may upload with just file + preset (keep the limits tight)" />
      </div>
    </Modal>
  );
}

function PresetsTab() {
  const toast = useToast();
  const confirm = useConfirm();
  const { can } = useSession();
  const list = useLoad(() => get('/presets'), []);
  const [editing, setEditing] = useState(null); // preset object, or {} for new
  const open = async (name) => {
    try {
      setEditing(await get('/presets/' + encodeURIComponent(name)));
    } catch (e) {
      toast.error(e);
    }
  };
  return (
    <Card
      title="Upload presets"
      actions={
        can('admin') && (
          <Button small kind="primary" icon={Plus} onClick={() => setEditing({})}>
            New preset
          </Button>
        )
      }
    >
      <p className="muted small">A preset is a saved set of upload options: a website sends preset=signup instead of repeating folder, tags and limits.</p>
      <ErrorBox error={list.error} retry={list.reload} />
      {list.loading && !list.data && <Spinner />}
      {list.data && list.data.presets.length === 0 && <Empty icon={SlidersHorizontal} title="No presets yet" />}
      <div className="list">
        {list.data &&
          list.data.presets.map((p) => (
            <div className="list-item" key={p.name}>
              <div className="grow">
                <p>
                  <strong>{p.name}</strong> {p.unsigned && <Badge tone="warn">unsigned</Badge>} {p.moderation === 'manual' && <Badge>moderated</Badge>}
                </p>
                <p className="muted small">
                  {p.folder ? `→ ${p.folder}/` : 'top level'}
                  {p.tags && p.tags.length ? ` · tags ${p.tags.join(', ')}` : ''}
                  {p.maxBytes ? ` · max ${bytes(p.maxBytes)}` : ''}
                  {p.transformation ? ` · ${p.transformation}` : ''}
                </p>
              </div>
              {can('admin') && (
                <>
                  <Button small icon={Pencil} aria-label={'Edit ' + p.name} onClick={() => open(p.name)} />
                  <Button
                    small
                    kind="danger-ghost"
                    icon={Trash2}
                    aria-label={'Delete ' + p.name}
                    onClick={async () => {
                      if (!(await confirm({ title: `Delete preset ${p.name}?`, message: 'Uploads that name it will fail.', confirm: 'Delete', danger: true }))) return;
                      try {
                        await del('/presets/' + encodeURIComponent(p.name));
                        toast.ok('Deleted');
                        list.reload(true);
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
      {editing && (
        <PresetDialog
          preset={editing.name ? editing : null}
          onClose={() => setEditing(null)}
          onSaved={() => {
            setEditing(null);
            list.reload(true);
          }}
        />
      )}
    </Card>
  );
}

function TransformDialog({ t, onClose, onSaved }) {
  const toast = useToast();
  const [name, setName] = useState(t ? t.name : '');
  const [transformation, setTransformation] = useState(t ? t.transformation : '');
  const [unsigned, setUnsigned] = useState(t ? !!t.allowUnsigned : true);
  const [busy, setBusy] = useState(false);
  return (
    <Modal
      title={t ? `t_${t.name}` : 'New named transform'}
      onClose={onClose}
      footer={
        <>
          <Button onClick={onClose}>Cancel</Button>
          <Button
            kind="primary"
            busy={busy}
            disabled={!name || !transformation}
            onClick={async () => {
              setBusy(true);
              try {
                await put('/transforms/' + encodeURIComponent(name), { transformation, allowUnsigned: unsigned });
                toast.ok(`t_${name} saved`);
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
        <Field label="Name" hint="URLs use /img/t_<name>/<id>.">
          <input value={name} onChange={(e) => setName(e.target.value.trim())} disabled={!!t} autoCapitalize="off" placeholder="avatar" />
        </Field>
        <Field label="Transformation">
          <input className="tx-string" value={transformation} onChange={(e) => setTransformation(e.target.value)} placeholder="w_200,h_200,c_thumb,g_face,r_max" />
        </Field>
        <Toggle checked={unsigned} onChange={setUnsigned} label="Usable without a signature when signed delivery is on" />
      </div>
    </Modal>
  );
}

function TransformsTab() {
  const toast = useToast();
  const confirm = useConfirm();
  const { can } = useSession();
  const list = useLoad(() => get('/transforms'), []);
  const [editing, setEditing] = useState(null);
  return (
    <Card
      title="Named transforms"
      actions={
        can('admin') && (
          <Button small kind="primary" icon={Plus} onClick={() => setEditing({})}>
            New
          </Button>
        )
      }
    >
      <p className="muted small">Short names for long transformations: /img/t_avatar/&lt;id&gt; instead of the whole chain. Change it here and every URL follows.</p>
      <ErrorBox error={list.error} retry={list.reload} />
      {list.loading && !list.data && <Spinner />}
      {list.data && list.data.transforms.length === 0 && <Empty icon={Wand2} title="No named transforms yet" />}
      <div className="list">
        {list.data &&
          list.data.transforms.map((t) => (
            <div className="list-item" key={t.name}>
              <div className="grow" style={{ minWidth: 0 }}>
                <p>
                  <strong className="mono">t_{t.name}</strong> {t.allowUnsigned && <Badge>unsigned ok</Badge>}
                </p>
                <p className="muted small mono break">{t.transformation}</p>
              </div>
              <CopyButton text={`t_${t.name}`} label="Copy" />
              {can('admin') && (
                <>
                  <Button small icon={Pencil} aria-label={'Edit ' + t.name} onClick={() => setEditing(t)} />
                  <Button
                    small
                    kind="danger-ghost"
                    icon={Trash2}
                    aria-label={'Delete ' + t.name}
                    onClick={async () => {
                      if (!(await confirm({ title: `Delete t_${t.name}?`, message: 'URLs that use it will answer 400.', confirm: 'Delete', danger: true }))) return;
                      try {
                        await del('/transforms/' + encodeURIComponent(t.name));
                        toast.ok('Deleted');
                        list.reload(true);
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
      {editing && (
        <TransformDialog
          t={editing.name ? editing : null}
          onClose={() => setEditing(null)}
          onSaved={() => {
            setEditing(null);
            list.reload(true);
          }}
        />
      )}
    </Card>
  );
}

export default function Presets() {
  return (
    <>
      <PageHead title="Presets & transforms" />
      <div className="grid-2">
        <PresetsTab />
        <TransformsTab />
      </div>
    </>
  );
}

export { splitTags };
