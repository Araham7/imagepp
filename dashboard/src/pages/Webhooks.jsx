import { useState } from 'react';
import { History, KeyRound, Pencil, Plus, Send, Trash2, Webhook } from 'lucide-react';
import { del, get, patch, post } from '../api.js';
import { useLiveRefresh } from '../session.jsx';
import { Badge, Button, Card, CopyButton, Empty, ErrorBox, Field, Modal, PageHead, Pager, Spinner, Toggle, useConfirm, useLoad, useToast } from '../ui.jsx';
import { ago, dateTime } from '../util.js';

export function SecretBox({ title, secret, note }) {
  return (
    <div className="secret-box">
      <strong>{title}</strong>
      <code>{secret}</code>
      <div className="row between">
        <span className="small">{note || 'Shown only now. Copy it somewhere safe.'}</span>
        <CopyButton text={secret} />
      </div>
    </div>
  );
}

function WebhookDialog({ wh, events, onClose, onSaved }) {
  const toast = useToast();
  const [url, setUrl] = useState(wh ? wh.url : 'https://');
  const [description, setDescription] = useState(wh ? wh.description : '');
  const [chosen, setChosen] = useState(wh ? wh.events : ['image.uploaded']);
  const [busy, setBusy] = useState(false);
  const [secret, setSecret] = useState('');
  if (secret)
    return (
      <Modal title="Webhook added" onClose={onSaved} footer={<Button kind="primary" onClick={onSaved}>Done</Button>}>
        <SecretBox title="Signing secret" secret={secret} note="Check the Imagepp-Signature header with it. Shown only now." />
      </Modal>
    );
  return (
    <Modal
      title={wh ? 'Edit webhook' : 'New webhook'}
      onClose={onClose}
      wide
      footer={
        <>
          <Button onClick={onClose}>Cancel</Button>
          <Button
            kind="primary"
            busy={busy}
            disabled={!url || !chosen.length}
            onClick={async () => {
              setBusy(true);
              try {
                if (wh) {
                  await patch('/webhooks/' + wh.id, { url, description, events: chosen });
                  toast.ok('Saved');
                  onSaved();
                } else {
                  const r = await post('/webhooks', { url, description, events: chosen });
                  setSecret(r.secret);
                }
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
        <Field label="URL" hint="imagepp POSTs JSON here. Must be https (or http on a private network if allowed).">
          <input type="url" value={url} onChange={(e) => setUrl(e.target.value)} autoCapitalize="off" />
        </Field>
        <Field label="Description">
          <input value={description} onChange={(e) => setDescription(e.target.value)} placeholder="My website" />
        </Field>
        <Field label="Events">
          <div className="checks">
            {events.map((ev) => (
              <label key={ev}>
                <input type="checkbox" checked={chosen.includes(ev)} onChange={(e) => setChosen(e.target.checked ? [...chosen, ev] : chosen.filter((x) => x !== ev))} />
                <span className="mono small">{ev}</span>
              </label>
            ))}
          </div>
        </Field>
      </div>
    </Modal>
  );
}

const STATUS_TONE = { delivered: 'ok', failed: 'danger', pending: 'warn' };

function Deliveries({ wh, onClose }) {
  const toast = useToast();
  const [offset, setOffset] = useState(0);
  const list = useLoad(() => get(`/webhooks/${wh.id}/deliveries`, { offset, limit: 20 }), [offset]);
  useLiveRefresh(['webhook.'], () => list.reload(true), 300);
  return (
    <Modal title={`Deliveries · ${wh.url}`} onClose={onClose} wide>
      <ErrorBox error={list.error} retry={list.reload} />
      {list.loading && !list.data && <Spinner />}
      {list.data && list.data.deliveries.length === 0 && <p className="muted">Nothing sent yet.</p>}
      <div className="list">
        {list.data &&
          list.data.deliveries.map((d) => (
            <div className="list-item" key={d.id} style={{ alignItems: 'flex-start' }}>
              <div className="grow" style={{ minWidth: 0 }}>
                <p className="row">
                  <Badge tone={STATUS_TONE[d.status]}>{d.status}</Badge>
                  <span className="mono small">{d.type}</span>
                  <span className="muted small">#{d.id}</span>
                </p>
                <p className="muted small">
                  {dateTime(d.createdAt)} · {d.attempts} attempt{d.attempts === 1 ? '' : 's'}
                  {d.lastStatus ? ` · HTTP ${d.lastStatus}` : ''}
                  {d.lastDurationMs ? ` · ${d.lastDurationMs} ms` : ''}
                  {d.status === 'pending' && d.nextAttemptAt ? ` · next try ${ago(d.nextAttemptAt).replace(' ago', '')}` : ''}
                </p>
                {d.lastError && <p className="field-error small break">{d.lastError}</p>}
              </div>
              <Button
                small
                onClick={async () => {
                  try {
                    await post(`/webhooks/deliveries/${d.id}/redeliver`);
                    toast.ok('Queued again');
                    list.reload(true);
                  } catch (e) {
                    toast.error(e);
                  }
                }}
              >
                Send again
              </Button>
            </div>
          ))}
      </div>
      {list.data && <Pager offset={offset} limit={20} total={list.data.total} onChange={setOffset} />}
    </Modal>
  );
}

export default function Webhooks() {
  const toast = useToast();
  const confirm = useConfirm();
  const list = useLoad(() => get('/webhooks'), []);
  const events = useLoad(() => get('/webhooks/events').then((d) => d.events), []);
  const [editing, setEditing] = useState(null);
  const [showing, setShowing] = useState(null);
  const [secret, setSecret] = useState(null);

  const run = async (fn, msg) => {
    try {
      const r = await fn();
      if (msg) toast.ok(msg);
      list.reload(true);
      return r;
    } catch (e) {
      toast.error(e);
      return null;
    }
  };

  return (
    <>
      <PageHead
        title="Webhooks"
        subtitle="imagepp tells your website when images are uploaded, changed, deleted or moderated."
        actions={
          <Button kind="primary" icon={Plus} onClick={() => setEditing({})}>
            New webhook
          </Button>
        }
      />
      <ErrorBox error={list.error} retry={list.reload} />
      {list.loading && !list.data && <Spinner />}
      {list.data && list.data.webhooks.length === 0 && <Empty icon={Webhook} title="No webhooks yet" />}
      {list.data &&
        list.data.webhooks.map((w) => (
          <Card key={w.id}>
            <div className="row between" style={{ alignItems: 'flex-start' }}>
              <div className="grow" style={{ minWidth: 0 }}>
                <p className="break">
                  <strong>{w.description || w.url}</strong> {w.enabled ? <Badge tone="ok">on</Badge> : <Badge>off</Badge>}
                </p>
                {w.description && <p className="muted small break">{w.url}</p>}
                <div className="chips" style={{ marginTop: '0.35rem' }}>
                  {w.events.map((e) => (
                    <span key={e} className="chip plain mono">
                      {e}
                    </span>
                  ))}
                </div>
              </div>
              <Toggle checked={w.enabled} onChange={(v) => run(() => patch('/webhooks/' + w.id, { enabled: v }), v ? 'Switched on' : 'Switched off')} label="" />
            </div>
            <div className="row" style={{ marginTop: '0.75rem' }}>
              <Button small icon={History} onClick={() => setShowing(w)}>
                Deliveries
              </Button>
              <Button small icon={Send} onClick={() => run(() => post(`/webhooks/${w.id}/test`), 'Test ping queued: see Deliveries')}>
                Test
              </Button>
              <Button small icon={Pencil} onClick={() => setEditing(w)}>
                Edit
              </Button>
              <Button
                small
                icon={KeyRound}
                onClick={async () => {
                  if (!(await confirm({ title: 'New signing secret?', message: 'The old secret stops working at once: update your website after this.', confirm: 'Make new secret' }))) return;
                  const r = await run(() => post(`/webhooks/${w.id}/rotate`));
                  if (r) setSecret(r.secret);
                }}
              >
                New secret
              </Button>
              <Button
                small
                kind="danger-ghost"
                icon={Trash2}
                onClick={async () => {
                  if (!(await confirm({ title: 'Delete this webhook?', message: w.url, confirm: 'Delete', danger: true }))) return;
                  run(() => del('/webhooks/' + w.id), 'Deleted');
                }}
              >
                Delete
              </Button>
            </div>
          </Card>
        ))}
      {editing && (
        <WebhookDialog
          wh={editing.id ? editing : null}
          events={events.data || []}
          onClose={() => setEditing(null)}
          onSaved={() => {
            setEditing(null);
            list.reload(true);
          }}
        />
      )}
      {showing && <Deliveries wh={showing} onClose={() => setShowing(null)} />}
      {secret && (
        <Modal title="New signing secret" onClose={() => setSecret(null)} footer={<Button kind="primary" onClick={() => setSecret(null)}>Done</Button>}>
          <SecretBox title="Signing secret" secret={secret} />
        </Modal>
      )}
    </>
  );
}
