// Video jobs: what the media queue is doing (transcodes, HLS / DASH, posters made in the background),
// with retry for failed jobs and cancel for waiting ones. Refreshes by itself while something runs.
import { useEffect } from 'react';
import { Link } from 'react-router-dom';
import { Clapperboard, RefreshCw, RotateCcw, X } from 'lucide-react';
import { get, post } from '../api.js';
import { useSession } from '../session.jsx';
import { Badge, Button, Card, Empty, ErrorBox, PageHead, Spinner, Stat, useLoad, useToast } from '../ui.jsx';
import { number } from '../util.js';

// the server's job states: waiting | active | done | failed (a cancelled job leaves the list)
const TONE = { waiting: 'plain', active: 'accent', done: 'ok', failed: 'danger' };
const LABEL = { active: 'running' };

function when(ms) {
  if (!ms) return '';
  const s = Math.max(0, Math.round((Date.now() - ms) / 1000));
  if (s < 60) return `${s} s ago`;
  if (s < 3600) return `${Math.floor(s / 60)} min ago`;
  return new Date(ms).toLocaleString();
}

// 0.23.0: who made a job's H.264 (cpu | nvenc | vaapi | qsv | v4l2m2m)
const ENCODER = { cpu: 'CPU', nvenc: 'NVIDIA GPU', vaapi: 'GPU (VAAPI)', qsv: 'Intel Quick Sync', v4l2m2m: 'board encoder (V4L2)' };
const encoderName = (e) => ENCODER[e] || e;

function madeOn(j) {
  if (!j.encoder) return '';
  return j.fallbackFrom ? ` · made on the CPU (${j.fallbackFrom} failed)` : ` · made on ${encoderName(j.encoder)}`;
}

function took(j) {
  if (!j.startedAt) return '';
  const ms = (j.finishedAt || Date.now()) - j.startedAt;
  return ms < 1000 ? `${ms} ms` : `${(ms / 1000).toFixed(1)} s`;
}

export default function VideoJobs() {
  const toast = useToast();
  const { can } = useSession();
  const st = useLoad(() => get('/media/jobs?list=true'), []);
  const d = st.data;
  const busy = d && (d.waiting > 0 || d.active > 0);

  // poll every 2 s while something waits or runs, every 10 s otherwise
  useEffect(() => {
    const t = window.setInterval(() => st.reload(true), busy ? 2000 : 10000);
    return () => window.clearInterval(t);
  }, [busy]); // eslint-disable-line react-hooks/exhaustive-deps

  const act = async (what, key) => {
    try {
      await post(`/media/jobs/${what}`, { key });
      toast.ok(what === 'retry' ? 'Queued again' : 'Cancelled');
    } catch (e) {
      toast.error(e);
    } finally {
      st.reload(true);
    }
  };

  const jobs = (d && d.jobs) || [];
  return (
    <>
      <PageHead
        title="Video jobs"
        subtitle="Video versions the server makes in the background: transcodes, HLS / DASH streams, posters."
        actions={
          <Button icon={RefreshCw} onClick={() => st.reload(true)}>
            Refresh
          </Button>
        }
      />
      <ErrorBox error={st.error} retry={st.reload} />
      {!d && st.loading && <Spinner />}
      {d && !d.available && (
        <Empty icon={Clapperboard} title="Video is off">
          This server has no ffmpeg, so there are no video jobs.
        </Empty>
      )}
      {d && d.available && (
        <>
          <div className="stats" data-testid="jobs-stats">
            <Stat label="Waiting" value={number(d.waiting)} />
            <Stat label="Running" value={number(d.active)} tone={d.active ? 'accent' : undefined} />
            <Stat label="Failed" value={number(d.failed)} tone={d.failed ? 'danger' : undefined} />
            <Stat label="Queue" value={d.backend === 'redis' ? 'Redis (bullmq)' : 'in memory'} />
            {d.encoder && <Stat label="Encoder" value={encoderName(d.encoder)} />}
          </div>
          <Card title={`Jobs (${jobs.length})`} className="mt">
            {!jobs.length ? (
              <p className="muted">Nothing yet. A video URL that needs a new version (a size, HLS, …) shows up here while it is made.</p>
            ) : (
              <div className="jobs" data-testid="jobs-list">
                {jobs.map((j) => (
                  <div className="job" key={j.key + (j.queuedAt || '')} data-state={j.state}>
                    <div className="job-main">
                      <Badge tone={TONE[j.state] || 'plain'}>{LABEL[j.state] || j.state}</Badge>
                      <Link to={`/images/${encodeURIComponent(j.imageId)}`} className="job-id">
                        {j.imageId}
                      </Link>
                      <code className="job-tx">{j.transformation || 'original'}</code>
                    </div>
                    {j.state === 'active' && (
                      <div className="job-progress" aria-label={`${j.progress || 0}%`}>
                        <span style={{ width: `${j.progress || 0}%` }} />
                      </div>
                    )}
                    {j.error && <div className="job-error">{j.error}</div>}
                    <div className="job-meta muted">
                      {j.state === 'active' ? `started ${when(j.startedAt)}, ${j.progress || 0}%` : j.finishedAt ? `${when(j.finishedAt)} · took ${took(j)}${madeOn(j)}` : `queued ${when(j.queuedAt)}`}
                    </div>
                    {can('write') && (j.state === 'failed' || j.state === 'waiting') && (
                      <div className="job-actions">
                        {j.state !== 'waiting' && (
                          <Button small icon={RotateCcw} onClick={() => act('retry', j.key)}>
                            Retry
                          </Button>
                        )}
                        {j.state === 'waiting' && (
                          <Button small icon={X} onClick={() => act('cancel', j.key)}>
                            Cancel
                          </Button>
                        )}
                      </div>
                    )}
                  </div>
                ))}
              </div>
            )}
          </Card>
        </>
      )}
    </>
  );
}
