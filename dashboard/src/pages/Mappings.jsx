// Upload mappings (Stage 8b): /img/[tx/]@<name>/<path> fetches <origin><path> the first time, then
// imagepp keeps and serves it like any upload.
import { useState } from 'react';
import { ExternalLink, Link2, Pencil, Plus, Trash2 } from 'lucide-react';
import { Link } from 'react-router-dom';
import { del, get, put } from '../api.js';
import { useSession } from '../session.jsx';
import { Badge, Button, Card, CopyButton, Empty, ErrorBox, Field, Modal, PageHead, Spinner, Toggle, useConfirm, useLoad, useToast } from '../ui.jsx';
import { dateTime } from '../util.js';

function MappingDialog({ mapping, onClose, onSaved }) {
  const toast = useToast();
  const isNew = !mapping;
  const m = mapping || {};
  const [name, setName] = useState(m.name || '');
  const [origin, setOrigin] = useState(m.origin || '');
  const [folder, setFolder] = useState(m.folder || '');
  const [access, setAccess] = useState(m.access || 'public');
  const [allowPrivate, setAllowPrivate] = useState(!!m.allowPrivate);
  const [busy, setBusy] = useState(false);
  const save = async () => {
    setBusy(true);
    try {
      const body = { origin, access, allowPrivate };
      if (folder.trim()) body.folder = folder.trim();
      await put('/mappings/' + encodeURIComponent(name), body);
      toast.ok(`Mapping ${name} saved`);
      onSaved();
    } catch (e) {
      toast.error(e);
    } finally {
      setBusy(false);
    }
  };
  return (
    <Modal
      title={isNew ? 'New upload mapping' : `Mapping @${m.name}`}
      onClose={onClose}
      footer={
        <>
          <Button onClick={onClose}>Cancel</Button>
          <Button kind="primary" busy={busy} disabled={!name || !origin} onClick={save} data-testid="mapping-save">
            Save
          </Button>
        </>
      }
    >
      <div className="form">
        <Field label="Name" hint="1-24 lower-case letters, digits and -. URLs use /img/@<name>/<path>.">
          <input value={name} onChange={(e) => setName(e.target.value.trim().toLowerCase())} disabled={!isNew} autoCapitalize="off" placeholder="old-site" data-testid="mapping-name" />
        </Field>
        <Field label="Origin" hint="The path in the URL is added to this. Ends with /.">
          <input type="url" value={origin} onChange={(e) => setOrigin(e.target.value.trim())} placeholder="https://old-site.example.com/media/" data-testid="mapping-origin" />
        </Field>
        <div className="form-row">
          <Field label="Folder" hint="Where fetched pictures go (empty = the name).">
            <input value={folder} onChange={(e) => setFolder(e.target.value)} placeholder={name || 'old-site'} />
          </Field>
          <Field label="Access">
            <select value={access} onChange={(e) => setAccess(e.target.value)}>
              <option value="public">Public</option>
              <option value="private">Private (signed URLs only)</option>
            </select>
          </Field>
        </div>
        <Toggle checked={allowPrivate} onChange={setAllowPrivate} label="The origin is on a private / local network (intranet server)" />
      </div>
    </Modal>
  );
}

function TryIt({ m }) {
  const [path, setPath] = useState('');
  const [shown, setShown] = useState('');
  const [failed, setFailed] = useState(false);
  const url = (p) => `/img/w_480,c_limit,f_auto/@${m.name}/${p.replace(/^\/+/, '')}`;
  return (
    <form
      className="stack"
      onSubmit={(e) => {
        e.preventDefault();
        if (!path.trim()) return;
        setFailed(false);
        setShown(url(path.trim()));
      }}
    >
      <div className="input-with-button">
        <input value={path} onChange={(e) => setPath(e.target.value)} placeholder="products/shoe.jpg" aria-label={`Path at ${m.origin}`} data-testid={`try-${m.name}`} />
        <Button type="submit" small icon={ExternalLink}>
          Fetch
        </Button>
      </div>
      {shown && !failed && <img src={shown} alt="" style={{ maxWidth: '100%', borderRadius: 8 }} onError={() => setFailed(true)} data-testid="try-preview" />}
      {shown && failed && <p className="field-error small">Not found at the origin, not a picture, or the origin did not answer.</p>}
      {shown && <p className="muted tiny mono break">{shown}</p>}
    </form>
  );
}

export default function Mappings() {
  const toast = useToast();
  const confirm = useConfirm();
  const { can } = useSession();
  const list = useLoad(() => get('/mappings'), []);
  const [editing, setEditing] = useState(null);
  const base = window.location.origin;
  return (
    <>
      <PageHead
        title="Upload mappings"
        subtitle="Move from an old site without uploading everything: imagepp fetches each picture the first time it is asked for, then keeps it."
        actions={
          can('admin') && (
            <Button kind="primary" icon={Plus} onClick={() => setEditing({})} data-testid="mapping-new">
              New mapping
            </Button>
          )
        }
      />
      <ErrorBox error={list.error} retry={list.reload} />
      {list.loading && !list.data && <Spinner />}
      {list.data && list.data.mappings.length === 0 && (
        <Empty icon={Link2} title="No upload mappings yet">
          Add one, then use /img/@name/path/to/picture.jpg in your pages.
        </Empty>
      )}
      <div className="grid-2">
        {list.data &&
          list.data.mappings.map((m) => (
            <Card
              key={m.name}
              title={<span className="mono">@{m.name}</span>}
              actions={
                can('admin') && (
                  <>
                    <Button small icon={Pencil} aria-label={'Edit ' + m.name} onClick={() => setEditing(m)} />
                    <Button
                      small
                      kind="danger-ghost"
                      icon={Trash2}
                      aria-label={'Delete ' + m.name}
                      onClick={async () => {
                        if (!(await confirm({ title: `Delete @${m.name}?`, message: 'Pictures it already fetched stay. New paths will answer 404.', confirm: 'Delete', danger: true }))) return;
                        try {
                          await del('/mappings/' + encodeURIComponent(m.name));
                          toast.ok('Deleted');
                          list.reload(true);
                        } catch (e) {
                          toast.error(e);
                        }
                      }}
                    />
                  </>
                )
              }
            >
              <dl className="kv">
                <dt>Origin</dt>
                <dd className="mono break">{m.origin}</dd>
                <dt>Folder</dt>
                <dd>
                  <Link to={'/library?folder=' + encodeURIComponent(m.folder)}>{m.folder || 'top level'}</Link>
                </dd>
                <dt>Access</dt>
                <dd>
                  {m.access === 'private' ? <Badge tone="accent">private</Badge> : 'public'} {m.allowPrivate && <Badge>private network</Badge>}
                </dd>
                <dt>Changed</dt>
                <dd>{dateTime(m.updatedAt)}</dd>
                <dt>URL</dt>
                <dd className="row">
                  <code className="break">{`${base}/img/w_400/@${m.name}/<path>`}</code>
                  <CopyButton text={`${base}/img/w_400/@${m.name}/`} />
                </dd>
              </dl>
              <p className="small mt">Try a path:</p>
              <TryIt m={m} />
            </Card>
          ))}
      </div>
      {editing && (
        <MappingDialog
          mapping={editing.name ? editing : null}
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
