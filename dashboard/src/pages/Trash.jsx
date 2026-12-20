import { useState } from 'react';
import { ArchiveRestore, Trash2 } from 'lucide-react';
import { del, get, post } from '../api.js';
import { useLiveRefresh, useSession } from '../session.jsx';
import { Button, Empty, ErrorBox, PageHead, Pager, Spinner, useConfirm, useLoad, useToast } from '../ui.jsx';
import { ImageThumb } from '../components.jsx';
import { ago, bytes, until } from '../util.js';

const LIMIT = 24;

export default function Trash() {
  const toast = useToast();
  const confirm = useConfirm();
  const { can, system } = useSession();
  const [offset, setOffset] = useState(0);
  const list = useLoad(() => get('/trash', { offset, limit: LIMIT }), [offset]);
  useLiveRefresh(['image.'], () => list.reload(true), 800);
  const d = list.data;
  const days = d ? d.retentionDays : system && system.limits.trashRetentionDays;

  const restore = async (id) => {
    try {
      await post(`/images/${encodeURIComponent(id)}/restore`);
      toast.ok(`${id} is back`);
      list.reload(true);
    } catch (e) {
      toast.error(e);
    }
  };
  const purge = async (id) => {
    if (!(await confirm({ title: 'Delete for good?', message: `${id} and all its versions are removed. This can't be undone.`, confirm: 'Delete for good', danger: true }))) return;
    try {
      await del(`/images/${encodeURIComponent(id)}`, { permanent: true });
      toast.ok('Deleted for good');
      list.reload(true);
    } catch (e) {
      toast.error(e);
    }
  };

  return (
    <>
      <PageHead
        title="Trash"
        subtitle={days ? `Deleted images stay ${days} days, then they are removed for good.` : 'The trash is off: deleting removes images at once.'}
        actions={
          can('admin') &&
          d &&
          d.total > 0 && (
            <Button
              kind="danger"
              icon={Trash2}
              onClick={async () => {
                if (!(await confirm({ title: 'Empty the trash?', message: `${d.total} image(s) are removed for good.`, confirm: 'Empty trash', danger: true }))) return;
                try {
                  const r = await del('/trash');
                  toast.ok(`${r.removed ?? 0} image(s) removed`);
                  setOffset(0);
                  list.reload(true);
                } catch (e) {
                  toast.error(e);
                }
              }}
            >
              Empty trash
            </Button>
          )
        }
      />
      <ErrorBox error={list.error} retry={list.reload} />
      {!d && list.loading && <Spinner />}
      {d && d.images.length === 0 && <Empty icon={Trash2} title="The trash is empty" />}
      {d && d.images.length > 0 && (
        <div className="media-grid" style={{ gridTemplateColumns: 'repeat(auto-fill, minmax(170px, 1fr))' }}>
          {d.images.map((img) => (
            <div className="tile" key={img.id}>
              <ImageThumb image={img} />
              <div className="tile-info">
                <span className="name">{img.id}</span>
                <span className="muted">
                  {img.folder || 'top level'} · {bytes(img.bytes)}
                </span>
                <span className="muted">
                  deleted {ago(img.deletedAt)} · gone {until(img.purgeAt)}
                </span>
                {can('write') && (
                  <div className="row" style={{ marginTop: '0.35rem' }}>
                    <Button small kind="primary" icon={ArchiveRestore} onClick={() => restore(img.id)}>
                      Restore
                    </Button>
                    <Button small kind="danger-ghost" icon={Trash2} aria-label="Delete for good" onClick={() => purge(img.id)} />
                  </div>
                )}
              </div>
            </div>
          ))}
        </div>
      )}
      {d && <Pager offset={offset} limit={LIMIT} total={d.total} onChange={setOffset} />}
    </>
  );
}
