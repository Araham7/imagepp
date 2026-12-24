// CDN (Stage 8b): status of the purges and a purge by hand.
import { useState } from 'react';
import { Cloud, RefreshCw } from 'lucide-react';
import { get, post } from '../api.js';
import { Badge, Button, Card, ErrorBox, Field, PageHead, Spinner, Stat, useConfirm, useLoad, useToast } from '../ui.jsx';
import { dateTime, number } from '../util.js';

const NAMES = { cloudflare: 'Cloudflare', fastly: 'Fastly', webhook: 'Webhook (your own)', none: 'none' };

export default function Cdn() {
  const toast = useToast();
  const confirm = useConfirm();
  const st = useLoad(() => get('/cdn'), []);
  const [ids, setIds] = useState('');
  const [busy, setBusy] = useState('');
  const d = st.data;
  const purging = d && d.provider !== 'none';

  const purge = async (all) => {
    const list = ids.split(/[\s,]+/).map((x) => x.trim()).filter(Boolean);
    if (!all && !list.length) return;
    if (all && !(await confirm({ title: 'Purge everything at the CDN?', message: 'Every imagepp file is fetched from this server again on its next visit.', confirm: 'Purge all', danger: true }))) return;
    setBusy(all ? 'all' : 'ids');
    try {
      await post('/cdn/purge', all ? { all: true, wait: true } : { ids: list, wait: true });
      toast.ok(all ? 'Everything purged' : `${list.length} image(s) purged`);
      if (!all) setIds('');
    } catch (e) {
      toast.error(e);
    } finally {
      setBusy('');
      st.reload(true);
    }
  };

  return (
    <>
      <PageHead
        title="CDN"
        subtitle="imagepp tags every picture (Cache-Tag / Surrogate-Key) and purges it at the CDN when it changes."
        actions={
          <Button icon={RefreshCw} onClick={() => st.reload(true)}>
            Refresh
          </Button>
        }
      />
      <ErrorBox error={st.error} retry={st.reload} />
      {!d && st.loading && <Spinner />}
      {d && (
        <>
          <div className="stats">
            <Stat label="Provider" value={NAMES[d.provider] || d.provider} />
            <Stat label="Purges sent" value={number(d.sent)} />
            <Stat label="Failed" value={number(d.failed)} tone={d.failed ? 'danger' : undefined} />
            <Stat label="Last purge" value={d.lastPurgeAt ? dateTime(d.lastPurgeAt) : 'never'} />
          </div>
          <div className="grid-2 mt">
            <Card title="Settings">
              <dl className="kv" data-testid="cdn-status">
                <dt>Provider</dt>
                <dd>{purging ? <Badge tone="accent">{NAMES[d.provider] || d.provider}</Badge> : 'none (no purges)'}</dd>
                <dt>Tag headers</dt>
                <dd>{d.tags ? 'Cache-Tag + Surrogate-Key on every /img answer' : 'off'}</dd>
                <dt>URLs handed out</dt>
                <dd className="mono break">{d.url || 'this server (CDN_URL not set)'}</dd>
                <dt>Waiting to be sent</dt>
                <dd>{number(d.pending || 0)}</dd>
                {d.lastError && (
                  <>
                    <dt>Last error</dt>
                    <dd className="field-error break">{d.lastError}</dd>
                  </>
                )}
              </dl>
              {!purging && (
                <p className="muted small mt">
                  Set CDN_PROVIDER (cloudflare, fastly or webhook) with its keys, and CDN_URL, in the server&apos;s .env, then restart imagepp.
                </p>
              )}
            </Card>
            <Card title="Purge by hand">
              {purging ? (
                <div className="form">
                  <Field label="Image ids" hint="Separated by spaces, commas or new lines (up to 1000).">
                    <textarea value={ids} onChange={(e) => setIds(e.target.value)} placeholder="abc123 def456" data-testid="cdn-ids" />
                  </Field>
                  <div className="row">
                    <Button kind="primary" icon={Cloud} busy={busy === 'ids'} disabled={!ids.trim()} onClick={() => purge(false)} data-testid="cdn-purge">
                      Purge these
                    </Button>
                    <Button kind="danger-ghost" busy={busy === 'all'} onClick={() => purge(true)} data-testid="cdn-purge-all">
                      Purge everything
                    </Button>
                  </div>
                </div>
              ) : (
                <p className="muted small">No CDN to purge.</p>
              )}
            </Card>
          </div>
        </>
      )}
    </>
  );
}
