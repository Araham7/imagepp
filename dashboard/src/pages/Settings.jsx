import { LogOut, Trash } from 'lucide-react';
import { del, get } from '../api.js';
import { useEvents, useSession } from '../session.jsx';
import { Badge, Button, Card, PageHead, Spinner, useConfirm, useLoad, useToast } from '../ui.jsx';
import { bytes, dateTime, number } from '../util.js';

const yes = (v) => (v ? <Badge tone="ok">on</Badge> : <Badge>off</Badge>);

export default function SettingsPage() {
  const toast = useToast();
  const confirm = useConfirm();
  const { me, system, logout, can, expiresAt } = useSession();
  const { connected } = useEvents();
  const cache = useLoad(() => (can('read') ? get('/cache/stats') : Promise.resolve(null)), []);
  const s = system;
  return (
    <>
      <PageHead title="Settings" subtitle="What this server can do. Change these in the server's .env file and restart." />
      <div className="grid-2">
        <Card title="You">
          <dl className="kv">
            <dt>Key</dt>
            <dd>
              {me.name} <span className="mono muted small">{me.id}</span>
            </dd>
            <dt>Permissions</dt>
            <dd>{me.permissions.join(', ')}</dd>
            {expiresAt && (
              <>
                <dt>Logged out at the latest</dt>
                <dd>{dateTime(expiresAt)}</dd>
              </>
            )}
            {s && (
              <>
                <dt>Idle logout</dt>
                <dd>after {s.session.idleMinutes} min</dd>
              </>
            )}
            <dt>Live updates</dt>
            <dd>{connected ? <Badge tone="ok">connected</Badge> : <Badge>off</Badge>}</dd>
          </dl>
          <div style={{ marginTop: '1rem' }}>
            <Button icon={LogOut} onClick={logout}>
              Log out
            </Button>
          </div>
        </Card>
        {s ? (
          <Card title="Server">
            <dl className="kv">
              <dt>Version</dt>
              <dd>
                imagepp {s.version} · libvips {s.libvips}
              </dd>
              {s.publicUrl && (
                <>
                  <dt>Public URL</dt>
                  <dd className="break">{s.publicUrl}</dd>
                </>
              )}
              <dt>Largest upload</dt>
              <dd>{s.limits.maxUploadSize}</dd>
              <dt>Largest picture</dt>
              <dd>
                {number(s.limits.maxDimension)} px (renders up to {number(s.limits.maxTransformDimension)} px)
              </dd>
              <dt>Animated / PDF</dt>
              <dd>
                up to {s.limits.maxFrames} frames · PDF {s.features.pdf ? `on, ${s.limits.maxPdfPages} pages` : 'off'}
              </dd>
              {s.media && (
                <>
                  <dt>Video / sound</dt>
                  <dd>
                    {s.media.available
                      ? `video ${s.media.video ? 'on' : 'off'} · sound ${s.media.audio ? 'on' : 'off'}`
                      : 'off (ffmpeg not found)'}
                  </dd>
                  {s.media.available && (
                    <>
                      <dt>Largest video / sound</dt>
                      <dd>
                        {s.media.maxMediaSize} · {Math.round(s.media.maxDuration / 60)} min · {number(s.media.maxDimension)} px
                      </dd>
                      <dt>Resumable uploads</dt>
                      <dd>pieces of {bytes(s.media.chunkBytes)}</dd>
                      <dt>Video jobs</dt>
                      <dd>
                        {s.media.workers} at once · queue {s.media.queue === 'redis' ? 'in Redis (shared)' : 'in memory'}
                      </dd>
                    </>
                  )}
                </>
              )}
              <dt>Versions kept</dt>
              <dd>{s.limits.maxVersions}</dd>
              <dt>Trash</dt>
              <dd>{s.features.trash ? `${s.limits.trashRetentionDays} days` : 'off'}</dd>
              <dt>Moderation</dt>
              <dd>
                {s.moderation.mode}
                {s.moderation.folders.length ? ` (${s.moderation.folders.join(', ')})` : ''}
              </dd>
              <dt>Signed delivery</dt>
              <dd>{s.delivery.signedDelivery}</dd>
              <dt>Browser cache</dt>
              <dd>{s.delivery.maxAge} s</dd>
              <dt>AVIF</dt>
              <dd>{yes(s.features.avif)}</dd>
              <dt>Face detection</dt>
              <dd>{yes(s.features.faces)}</dd>
              <dt>Signed URLs</dt>
              <dd>{yes(s.features.signing)}</dd>
              <dt>Webhooks</dt>
              <dd>{yes(s.features.webhooks)}</dd>
              <dt>Upload from URL</dt>
              <dd>{yes(s.features.remoteUpload)}</dd>
              <dt>Strip metadata</dt>
              <dd>{yes(s.features.stripMetadata)}</dd>
              <dt>Audit log</dt>
              <dd>{yes(s.features.auditLog)}</dd>
              {s.ai && (
                <>
                  <dt>AI tags</dt>
                  <dd>
                    {yes(s.ai.tagging)}
                    {s.ai.taggingOnUpload ? ' · on upload' : ''}
                  </dd>
                  <dt>AI text (OCR)</dt>
                  <dd>
                    {yes(s.ai.ocr)}
                    {s.ai.ocrOnUpload ? ' · on upload' : ''}
                  </dd>
                  <dt>AI moderation</dt>
                  <dd>
                    {yes(s.ai.moderation)}
                    {s.moderation.mode === 'auto' ? ' · MODERATION=auto' : ''}
                  </dd>
                  <dt>Background removal</dt>
                  <dd>{yes(s.ai.backgroundRemoval)}</dd>
                  <dt>Enhance + object removal</dt>
                  <dd>{yes(s.ai.enhance && s.ai.objectRemoval)}</dd>
                </>
              )}
            </dl>
          </Card>
        ) : (
          <Spinner />
        )}
      </div>
      {cache.data && (
        <Card
          title="Render cache"
          className="mt"
          actions={
            can('admin') && (
              <Button
                small
                kind="danger-ghost"
                icon={Trash}
                onClick={async () => {
                  if (!(await confirm({ title: 'Clear the whole cache?', message: 'Every transformed image is rendered again on its next request.', confirm: 'Clear', danger: true }))) return;
                  try {
                    await del('/cache');
                    toast.ok('Cache cleared');
                    cache.reload(true);
                  } catch (e) {
                    toast.error(e);
                  }
                }}
              >
                Clear cache
              </Button>
            )
          }
        >
          <div className="stats" style={{ marginBottom: 0 }}>
            <div className="stat">
              <span className="stat-label">Renders kept</span>
              <span className="stat-value">{number(cache.data.entries)}</span>
            </div>
            <div className="stat">
              <span className="stat-label">Size</span>
              <span className="stat-value">{bytes(cache.data.bytes)}</span>
              <span className="stat-sub">of {bytes(cache.data.maxBytes)}</span>
            </div>
            <div className="stat">
              <span className="stat-label">Hit rate</span>
              <span className="stat-value">{Math.round((cache.data.hitRate || 0) * 100)}%</span>
            </div>
            <div className="stat">
              <span className="stat-label">Rendered since start</span>
              <span className="stat-value">{number(cache.data.renders)}</span>
            </div>
          </div>
        </Card>
      )}
    </>
  );
}
