import { useState } from 'react';
import { ScrollText } from 'lucide-react';
import { get } from '../api.js';
import { Empty, ErrorBox, Field, Card, PageHead, Pager, Spinner, useLoad } from '../ui.jsx';
import { dateTime } from '../util.js';

const LIMIT = 50;

export default function Audit() {
  const [actor, setActor] = useState('');
  const [action, setAction] = useState('');
  const [offset, setOffset] = useState(0);
  const [open, setOpen] = useState(null);
  const list = useLoad(() => get('/audit', { actor, action, offset, limit: LIMIT }), [actor, action, offset]);
  const d = list.data;
  return (
    <>
      <PageHead title="Audit log" subtitle="Who changed what, and when." />
      <div className="filters" style={{ gridTemplateColumns: 'repeat(auto-fit, minmax(10rem, 1fr))' }}>
        <Field label="Key (actor)">
          <input value={actor} onChange={(e) => { setActor(e.target.value.trim()); setOffset(0); }} placeholder="root or ak_…" autoCapitalize="off" />
        </Field>
        <Field label="Action">
          <input value={action} onChange={(e) => { setAction(e.target.value.trim()); setOffset(0); }} placeholder="image.upload, session.login…" autoCapitalize="off" />
        </Field>
      </div>
      <ErrorBox error={list.error} retry={list.reload} />
      {!d && list.loading && <Spinner />}
      {d && d.entries.length === 0 && <Empty icon={ScrollText} title="Nothing logged" />}
      {d && d.entries.length > 0 && (
        <Card>
          <div className="table-wrap">
            <table>
              <thead>
                <tr>
                  <th>When</th>
                  <th>Who</th>
                  <th>What</th>
                  <th>On</th>
                  <th>IP</th>
                </tr>
              </thead>
              <tbody>
                {d.entries.map((e) => (
                  <tr key={e.id} onClick={() => setOpen(open === e.id ? null : e.id)} style={{ cursor: 'pointer' }}>
                    <td className="small" style={{ whiteSpace: 'nowrap' }}>{dateTime(e.at)}</td>
                    <td className="mono small">{e.actor}</td>
                    <td>
                      <span className="mono small">{e.action}</span>
                      {open === e.id && e.detail && Object.keys(e.detail).length > 0 && (
                        <pre className="mono tiny break" style={{ whiteSpace: 'pre-wrap', margin: '0.4rem 0 0' }}>
                          {JSON.stringify(e.detail, null, 2)}
                        </pre>
                      )}
                    </td>
                    <td className="mono small break">{e.target}</td>
                    <td className="mono small muted">{e.ip}</td>
                  </tr>
                ))}
              </tbody>
            </table>
          </div>
          <p className="muted tiny">Tap a row for its details.</p>
        </Card>
      )}
      {d && <Pager offset={offset} limit={LIMIT} total={d.total} onChange={setOffset} />}
    </>
  );
}
