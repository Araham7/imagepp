import { useState } from 'react';
import { get } from '../api.js';
import { BarChart, Card, ErrorBox, PageHead, Spinner, Stat, useLoad } from '../ui.jsx';
import { bytes, number } from '../util.js';

export default function Usage() {
  const [days, setDays] = useState(30);
  const u = useLoad(() => get('/stats/usage', { days }), [days]);
  const d = u.data;
  const series = (key) => (d ? d.perDay.map((x) => ({ label: x.date.slice(5), value: x[key] })) : []);
  return (
    <>
      <PageHead
        title="Usage"
        subtitle={d ? `${d.from} to ${d.to} (UTC days)` : ' '}
        actions={
          <select value={days} onChange={(e) => setDays(Number(e.target.value))} aria-label="Period" style={{ width: 'auto' }}>
            <option value={7}>Last 7 days</option>
            <option value={30}>Last 30 days</option>
            <option value={90}>Last 90 days</option>
          </select>
        }
      />
      <ErrorBox error={u.error} retry={u.reload} />
      {!d && u.loading && <Spinner />}
      {d && (
        <>
          <div className="stats">
            <Stat label="Images delivered" value={number(d.total.deliveries)} sub={`${number(d.total.renders)} rendered · ${number(d.total.cacheHits)} from cache`} />
            <Stat label="Bytes served" value={bytes(d.total.bytesServed)} />
            <Stat label="Uploads" value={number(d.total.uploads)} sub={bytes(d.total.uploadBytes)} />
            <Stat label="API calls" value={number(d.total.apiCalls)} />
          </div>
          <div className="grid-2">
            <Card title="Images delivered per day">
              <BarChart data={series('deliveries')} format={number} />
            </Card>
            <Card title="Bytes served per day">
              <BarChart data={series('bytesServed')} format={bytes} />
            </Card>
            <Card title="Uploads per day">
              <BarChart data={series('uploads')} format={number} />
            </Card>
            <Card title="API calls per day">
              <BarChart data={series('apiCalls')} format={number} />
            </Card>
          </div>
          <Card title="By key" className="mt">
            <div className="table-wrap">
              <table>
                <thead>
                  <tr>
                    <th>Key</th>
                    <th>API calls</th>
                    <th>Uploads</th>
                    <th>Uploaded</th>
                    <th>Delivered</th>
                    <th>Served</th>
                  </tr>
                </thead>
                <tbody>
                  {d.perActor.length === 0 && (
                    <tr>
                      <td colSpan={6} className="muted">
                        Nothing counted yet (counters are written once a minute).
                      </td>
                    </tr>
                  )}
                  {d.perActor.map((a) => (
                    <tr key={a.actor}>
                      <td>
                        <strong>{a.name}</strong>
                        {a.name !== a.actor && <div className="mono muted tiny">{a.actor}</div>}
                      </td>
                      <td>{number(a.apiCalls)}</td>
                      <td>{number(a.uploads)}</td>
                      <td>{bytes(a.uploadBytes)}</td>
                      <td>{number(a.deliveries)}</td>
                      <td>{bytes(a.bytesServed)}</td>
                    </tr>
                  ))}
                </tbody>
              </table>
            </div>
          </Card>
        </>
      )}
    </>
  );
}
