import { Link, useNavigate } from 'react-router-dom';
import { Images, Upload } from 'lucide-react';
import { get } from '../api.js';
import { useEvents, useLiveRefresh, useSession } from '../session.jsx';
import { BarChart, Button, Card, Empty, ErrorBox, PageHead, Spinner, Stat, useLoad } from '../ui.jsx';
import { ImageTile, THUMB } from '../components.jsx';
import { bytes, number } from '../util.js';

const EVENT_LABEL = {
  'image.uploaded': 'Uploaded',
  'image.updated': 'Edited',
  'image.deleted': 'Deleted',
  'image.restored': 'Restored',
  'image.purged': 'Removed for good',
  'image.version_created': 'New version',
  'moderation.pending': 'Waiting for approval',
  'moderation.approved': 'Approved',
  'moderation.rejected': 'Rejected',
  'webhook.delivered': 'Webhook delivered',
  'webhook.failed': 'Webhook failed',
};

export default function Home() {
  const navigate = useNavigate();
  const { can, me } = useSession();
  const { recent } = useEvents();
  const stats = useLoad(() => get('/stats'), []);
  const latest = useLoad(() => get('/images', { limit: 12, thumb: THUMB }), []);
  useLiveRefresh(['image.', 'moderation.'], () => {
    stats.reload(true);
    latest.reload(true);
  });

  const s = stats.data;
  return (
    <>
      <PageHead
        title="Home"
        subtitle={`Logged in as ${me.name}`}
        actions={
          can('upload') && (
            <Button kind="primary" icon={Upload} onClick={() => navigate('/upload')}>
              Upload
            </Button>
          )
        }
      />
      <ErrorBox error={stats.error} retry={stats.reload} />
      {!s && stats.loading && <Spinner />}
      {s && (
        <>
          <div className="stats">
            <Stat label="Images" value={number(s.images)} sub={`${number(s.folders)} folders · ${number(s.tags)} tags`} onClick={() => navigate('/library')} />
            <Stat label="Stored" value={bytes(s.bytes)} sub={`+ ${bytes(s.versions.bytes)} in ${number(s.versions.count)} old versions`} />
            <Stat
              label="Waiting for approval"
              value={number(s.moderation.pending)}
              sub={`${number(s.moderation.rejected)} rejected`}
              tone={s.moderation.pending ? 'warn' : ''}
              onClick={can('moderate') ? () => navigate('/moderation') : undefined}
            />
            <Stat label="In the trash" value={number(s.trash.images)} sub={bytes(s.trash.bytes)} onClick={() => navigate('/trash')} />
          </div>
          <div className="grid-2">
            <Card title="Uploads, last 30 days">
              <BarChart
                data={s.uploadsPerDay.map((d) => ({ label: d.date.slice(5), value: d.count }))}
                format={(v) => `${v} image${v === 1 ? '' : 's'}`}
              />
            </Card>
            <Card title="By format">
              {s.byFormat.length === 0 && <p className="muted">No images yet.</p>}
              <div className="bars">
                {s.byFormat.map((f) => (
                  <div className="hbar" key={f.format}>
                    <span className="mono">{f.format}</span>
                    <span className="hbar-track">
                      <span className="hbar-fill" style={{ width: `${(f.images / Math.max(1, s.images)) * 100}%` }} />
                    </span>
                    <span className="muted small">
                      {number(f.images)} · {bytes(f.bytes)}
                    </span>
                  </div>
                ))}
              </div>
              <hr />
              <p className="muted small">
                Cache: {number(s.cache.entries)} renders, {bytes(s.cache.bytes)}
                {s.cache.hits + s.cache.misses > 0 && ` · ${Math.round(s.cache.hitRate * 100)}% hits`}
              </p>
            </Card>
          </div>
        </>
      )}

      <Card title="Latest images" actions={<Link to="/library">See all</Link>} className="mt">
        {latest.data && latest.data.images.length === 0 && (
          <Empty icon={Images} title="No images yet">
            {can('upload') && <Link to="/upload">Upload the first one</Link>}
          </Empty>
        )}
        {latest.data && latest.data.images.length > 0 && (
          <div className="media-grid">
            {latest.data.images.map((img) => (
              <ImageTile key={img.id} image={img} />
            ))}
          </div>
        )}
      </Card>

      <Card title="Live activity" className="mt">
        {recent.length === 0 ? (
          <p className="muted">Uploads, edits and moderation show here as they happen.</p>
        ) : (
          <div className="feed">
            {recent.map((e, i) => (
              <div className="feed-item" key={e.id + '-' + i}>
                <time>{new Date(e.at).toLocaleTimeString([], { hour: '2-digit', minute: '2-digit', second: '2-digit' })}</time>
                <span>{EVENT_LABEL[e.type] || e.type}</span>
                {e.data.id && (
                  <Link className="mono ellipsis" to={'/images/' + encodeURIComponent(e.data.id)}>
                    {e.data.id}
                  </Link>
                )}
                {e.data.webhookId && <span className="mono muted">{e.data.event}</span>}
              </div>
            ))}
          </div>
        )}
      </Card>
    </>
  );
}
