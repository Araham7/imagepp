import { useState } from 'react';
import { KeyRound, Pencil, Plus, RotateCw, Trash2 } from 'lucide-react';
import { del, get, patch, post } from '../api.js';
import { useSession } from '../session.jsx';
import { Badge, Button, Card, Empty, ErrorBox, Field, Modal, PageHead, Spinner, useConfirm, useLoad, useToast } from '../ui.jsx';
import { ago, dateTime, PERMISSION_HELP, PERMISSIONS } from '../util.js';
import { SecretBox } from './Webhooks.jsx';

function Perms({ value, onChange }) {
  return (
    <div className="check-cards">
      {PERMISSIONS.map((p) => (
        <label className="check-card" key={p}>
          <input type="checkbox" checked={value.includes(p)} onChange={(e) => onChange(e.target.checked ? [...value, p] : value.filter((x) => x !== p))} />
          <span>
            <strong>{p}</strong>
            <span className="muted small"> · {PERMISSION_HELP[p]}</span>
          </span>
        </label>
      ))}
    </div>
  );
}

function Created({ made, onClose }) {
  return (
    <Modal title={`Key for ${made.name}`} onClose={onClose} wide footer={<Button kind="primary" onClick={onClose}>Done</Button>}>
      <div className="stack">
        <SecretBox title="Key (appId:secret)" secret={`${made.id}:${made.secret}`} note="Use it as Authorization: Bearer <key>. Shown only now." />
        {made.connectionString && <SecretBox title="Connection string (IMAGEPP_URL for the SDKs)" secret={made.connectionString} note="Keep it on your server, never in a browser bundle." />}
      </div>
    </Modal>
  );
}

function KeyDialog({ app, onClose, onSaved }) {
  const toast = useToast();
  const [name, setName] = useState(app ? app.name : '');
  const [perms, setPerms] = useState(app ? app.permissions : ['upload', 'read']);
  const [busy, setBusy] = useState(false);
  return (
    <Modal
      title={app ? `Edit ${app.name}` : 'New API key'}
      onClose={onClose}
      footer={
        <>
          <Button onClick={onClose}>Cancel</Button>
          <Button
            kind="primary"
            busy={busy}
            disabled={!name || !perms.length}
            onClick={async () => {
              setBusy(true);
              try {
                if (app) {
                  await patch('/apps/' + app.id, { name, permissions: perms });
                  toast.ok('Saved');
                  onSaved(null);
                } else onSaved(await post('/apps', { name, permissions: perms }));
              } catch (e) {
                toast.error(e);
              } finally {
                setBusy(false);
              }
            }}
          >
            {app ? 'Save' : 'Create key'}
          </Button>
        </>
      }
    >
      <div className="form">
        <Field label="Name" hint="Who uses it: a website, an app, a person.">
          <input value={name} onChange={(e) => setName(e.target.value)} placeholder="my-website" />
        </Field>
        <Field label="Permissions" hint="Give only what it needs. A website usually needs upload + read.">
          <Perms value={perms} onChange={setPerms} />
        </Field>
      </div>
    </Modal>
  );
}

export default function Keys() {
  const toast = useToast();
  const confirm = useConfirm();
  const { me } = useSession();
  const list = useLoad(() => get('/apps'), []);
  const [editing, setEditing] = useState(null);
  const [made, setMade] = useState(null);
  const apps = list.data ? list.data.apps : [];

  return (
    <>
      <PageHead
        title="API keys"
        subtitle="Keys for your websites and apps. The root API_KEY from .env always works and is not listed."
        actions={
          <Button kind="primary" icon={Plus} onClick={() => setEditing({})}>
            New key
          </Button>
        }
      />
      <ErrorBox error={list.error} retry={list.reload} />
      {list.loading && !list.data && <Spinner />}
      {list.data && apps.length === 0 && <Empty icon={KeyRound} title="No app keys yet" />}
      {apps.length > 0 && (
        <Card>
          <div className="list">
            {apps.map((a) => (
              <div className="list-item" key={a.id} style={{ alignItems: 'flex-start', opacity: a.active ? 1 : 0.6 }}>
                <KeyRound size={18} className="muted" aria-hidden="true" style={{ marginTop: 3 }} />
                <div className="grow" style={{ minWidth: 0 }}>
                  <p>
                    <strong>{a.name}</strong> <span className="mono muted small">{a.id}</span> {!a.active && <Badge tone="danger">revoked</Badge>}
                    {a.id === me.id && <Badge tone="accent">you</Badge>}
                  </p>
                  <div className="chips" style={{ margin: '0.3rem 0' }}>
                    {a.permissions.map((p) => (
                      <span key={p} className="chip plain">
                        {p}
                      </span>
                    ))}
                  </div>
                  <p className="muted tiny">
                    created {dateTime(a.createdAt)} · last used {ago(a.lastUsedAt)}
                  </p>
                </div>
                {a.active && (
                  <div className="row">
                    <Button small icon={Pencil} aria-label={'Edit ' + a.name} onClick={() => setEditing(a)} />
                    <Button
                      small
                      icon={RotateCw}
                      aria-label={'New secret for ' + a.name}
                      onClick={async () => {
                        if (!(await confirm({ title: `New secret for ${a.name}?`, message: 'The old secret and its dashboard logins stop working at once.', confirm: 'Make new secret' }))) return;
                        try {
                          setMade({ ...(await post(`/apps/${a.id}/rotate`)), name: a.name });
                          list.reload(true);
                        } catch (e) {
                          toast.error(e);
                        }
                      }}
                    />
                    <Button
                      small
                      kind="danger-ghost"
                      icon={Trash2}
                      aria-label={'Revoke ' + a.name}
                      onClick={async () => {
                        if (!(await confirm({ title: `Revoke ${a.name}?`, message: 'Every request with this key fails from now on.', confirm: 'Revoke', danger: true }))) return;
                        try {
                          await del('/apps/' + a.id);
                          toast.ok('Revoked');
                          list.reload(true);
                        } catch (e) {
                          toast.error(e);
                        }
                      }}
                    />
                  </div>
                )}
              </div>
            ))}
          </div>
        </Card>
      )}
      {editing && (
        <KeyDialog
          app={editing.id ? editing : null}
          onClose={() => setEditing(null)}
          onSaved={(r) => {
            setEditing(null);
            if (r) setMade(r);
            list.reload(true);
          }}
        />
      )}
      {made && <Created made={made} onClose={() => setMade(null)} />}
    </>
  );
}
