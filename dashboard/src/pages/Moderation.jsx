import { useState } from 'react';
import { Link } from 'react-router-dom';
import { ShieldCheck, ShieldX } from 'lucide-react';
import { get, post } from '../api.js';
import { useLiveRefresh, useSession } from '../session.jsx';
import { Button, Empty, ErrorBox, Field, Modal, PageHead, Pager, Spinner, useLoad, useToast } from '../ui.jsx';
import { ImageThumb, THUMB } from '../components.jsx';
import { ago, bytes } from '../util.js';

const LIMIT = 24;

function RejectDialog({ count, onClose, onReject }) {
  const [reason, setReason] = useState('');
  const [busy, setBusy] = useState(false);
  return (
    <Modal
      title={count > 1 ? `Reject ${count} images` : 'Reject image'}
      onClose={onClose}
      footer={
        <>
          <Button onClick={onClose}>Cancel</Button>
          <Button
            kind="danger"
            busy={busy}
            onClick={async () => {
              setBusy(true);
              await onReject(reason.trim());
              setBusy(false);
            }}
          >
            Reject
          </Button>
        </>
      }
    >
      <Field label="Reason (optional)" hint="Stored with the image and sent in the moderation.rejected webhook.">
        <input value={reason} onChange={(e) => setReason(e.target.value)} maxLength={200} placeholder="Not a profile photo" />
      </Field>
    </Modal>
  );
}

export default function Moderation() {
  const toast = useToast();
  const { system } = useSession();
  const [status, setStatus] = useState('pending');
  const [offset, setOffset] = useState(0);
  const [selected, setSelected] = useState([]);
  const [rejecting, setRejecting] = useState(null); // ids
  const list = useLoad(() => get('/moderation', { status, offset, limit: LIMIT, thumb: THUMB }), [status, offset]);
  useLiveRefresh(['moderation.', 'image.'], () => list.reload(true), 600);

  const decide = async (ids, action, reason) => {
    try {
      if (ids.length === 1) await post(`/images/${encodeURIComponent(ids[0])}/${action}`, action === 'reject' ? { reason } : {});
      else await post('/moderation/bulk', { ids, action, ...(reason ? { reason } : {}) });
      toast.ok(`${ids.length} image${ids.length === 1 ? '' : 's'} ${action === 'approve' ? 'approved' : 'rejected'}`);
      setSelected((s) => s.filter((x) => !ids.includes(x)));
      list.reload(true);
    } catch (e) {
      toast.error(e);
    }
  };
  const toggle = (id) => setSelected((s) => (s.includes(id) ? s.filter((x) => x !== id) : [...s, id]));
  const d = list.data;
  const mode = system && system.moderation ? system.moderation.mode : '';

  return (
    <>
      <PageHead
        title="Moderation"
        subtitle={
          mode === 'manual'
            ? `New uploads${system.moderation.folders.length ? ' in ' + system.moderation.folders.join(', ') : ''} wait here before anyone can see them.`
            : mode === 'auto'
              ? `The AI scores new uploads${system.moderation.folders.length ? ' in ' + system.moderation.folders.join(', ') : ''}: clear ones are approved or rejected at once, unsure ones wait here.`
              : 'Moderation is off (MODERATION=off): only images set to pending by the API show here.'
        }
      />
      <div className="tabs" role="tablist">
        {['pending', 'rejected'].map((s) => (
          <button key={s} role="tab" aria-selected={status === s} className={status === s ? 'on' : ''} onClick={() => { setStatus(s); setOffset(0); setSelected([]); }}>
            {s === 'pending' ? 'Waiting' : 'Rejected'}
            {d && status === s ? ` (${d.total})` : ''}
          </button>
        ))}
      </div>
      <ErrorBox error={list.error} retry={list.reload} />
      {!d && list.loading && <Spinner />}
      {d && d.images.length === 0 && (
        <Empty icon={ShieldCheck} title={status === 'pending' ? 'Nothing waiting' : 'Nothing rejected'}>
          {status === 'pending' ? 'New uploads that need a decision show up here by themselves.' : ''}
        </Empty>
      )}
      {d && d.images.length > 0 && (
        <div className="media-grid" style={{ gridTemplateColumns: 'repeat(auto-fill, minmax(170px, 1fr))' }}>
          {d.images.map((img) => (
            <div key={img.id} className={'tile' + (selected.includes(img.id) ? ' selected' : '')}>
              <button type="button" onClick={() => toggle(img.id)} aria-pressed={selected.includes(img.id)} aria-label={'Select ' + img.id} style={{ all: 'unset', cursor: 'pointer', display: 'block' }}>
                <ImageThumb image={img} />
              </button>
              <div className="tile-info">
                <Link className="name" to={'/images/' + encodeURIComponent(img.id)}>
                  {img.id}
                </Link>
                <span className="muted">
                  {img.folder || 'top level'} · {bytes(img.bytes)} · {ago(img.createdAt)}
                </span>
                {img.moderation.reason && <span className="muted">“{img.moderation.reason}”</span>}
                {img.analysis && img.analysis.moderation && (
                  <span className="muted" data-testid="ai-score">
                    AI score {img.analysis.moderation.score.toFixed(2)}
                    {img.moderation.by === 'ai' ? ' · decided by AI' : ''}
                  </span>
                )}
                <div className="row" style={{ marginTop: '0.35rem' }}>
                  <Button small kind="primary" icon={ShieldCheck} onClick={() => decide([img.id], 'approve')}>
                    Approve
                  </Button>
                  {status === 'pending' && (
                    <Button small icon={ShieldX} onClick={() => setRejecting([img.id])}>
                      Reject
                    </Button>
                  )}
                </div>
              </div>
            </div>
          ))}
        </div>
      )}
      {d && <Pager offset={offset} limit={LIMIT} total={d.total} onChange={setOffset} />}
      {selected.length > 0 && (
        <div className="selection-bar">
          <span className="grow">{selected.length} selected</span>
          <Button small onClick={() => setSelected([])}>Clear</Button>
          <Button small onClick={() => decide(selected, 'approve')}>Approve all</Button>
          {status === 'pending' && <Button small onClick={() => setRejecting(selected)}>Reject all</Button>}
        </div>
      )}
      {rejecting && (
        <RejectDialog
          count={rejecting.length}
          onClose={() => setRejecting(null)}
          onReject={async (reason) => {
            await decide(rejecting, 'reject', reason);
            setRejecting(null);
          }}
        />
      )}
    </>
  );
}
