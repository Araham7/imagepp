import { useEffect, useMemo, useState } from 'react';
import { useSearchParams } from 'react-router-dom';
import { CheckSquare, Filter, Images, Layers, RotateCw, Search, X } from 'lucide-react';
import { get, post } from '../api.js';
import { useLiveRefresh, useSession } from '../session.jsx';
import { Button, Empty, ErrorBox, Field, Modal, PageHead, Pager, Spinner, TagInput, useConfirm, useLoad, useToast } from '../ui.jsx';
import { ImageTile, THUMB } from '../components.jsx';
import { number } from '../util.js';

const LIMIT = 40;
const FILTER_KEYS = ['q', 'folder', 'recursive', 'tag', 'kind', 'format', 'access', 'moderation', 'ocr'];

export function useSuggestions() {
  const folders = useLoad(() => get('/folders').catch(() => ({ folders: [] })), []);
  const tags = useLoad(() => get('/tags').catch(() => ({ tags: [] })), []);
  return {
    folders: (folders.data && folders.data.folders.map((f) => f.path)) || [],
    tags: (tags.data && tags.data.tags.map((t) => t.tag)) || [],
    reload: () => {
      folders.reload(true);
      tags.reload(true);
    },
  };
}

// bulk edit: either `ids` (up to 100) or `query` (up to 1000, counted first)
export function BulkDialog({ ids, query, onClose, onDone, suggestions }) {
  const toast = useToast();
  const confirm = useConfirm();
  const [action, setAction] = useState('addTags');
  const [tags, setTags] = useState([]);
  const [folder, setFolder] = useState('');
  const [access, setAccess] = useState('private');
  const [count, setCount] = useState(ids ? ids.length : null);
  const [busy, setBusy] = useState(false);

  useEffect(() => {
    if (!query) return;
    post('/images/bulk', { query, dryRun: true })
      .then((d) => setCount(d.matched))
      .catch((e) => {
        toast.error(e);
        setCount(0);
      });
  }, []); // eslint-disable-line react-hooks/exhaustive-deps

  const run = async () => {
    const body = ids ? { ids } : { query };
    if (action === 'addTags') body.addTags = tags;
    if (action === 'removeTags') body.removeTags = tags;
    if (action === 'folder') body.folder = folder;
    if (action === 'access') body.access = access;
    if (action === 'delete') {
      if (!(await confirm({ title: 'Move to the trash?', message: `${count} image(s) go to the trash. You can restore them from there.`, confirm: 'Delete', danger: true })))
        return;
      body.delete = true;
    }
    if ((action === 'addTags' || action === 'removeTags') && !tags.length) return toast.error('Add at least one tag');
    setBusy(true);
    try {
      const r = await post('/images/bulk', body);
      const n = r.updated ?? r.deleted ?? 0;
      toast.ok(`${n} image${n === 1 ? '' : 's'} ${action === 'delete' ? 'moved to the trash' : 'updated'}`);
      onDone();
    } catch (e) {
      toast.error(e);
    } finally {
      setBusy(false);
    }
  };

  return (
    <Modal
      title={ids ? `${ids.length} selected` : 'Change every image that matches'}
      onClose={onClose}
      footer={
        <>
          <Button onClick={onClose}>Cancel</Button>
          <Button kind={action === 'delete' ? 'danger' : 'primary'} busy={busy} disabled={!count} onClick={run}>
            {action === 'delete' ? 'Delete' : 'Apply'} {count !== null ? `to ${number(count)}` : ''}
          </Button>
        </>
      }
    >
      <div className="form">
        {query && (
          <p className="notice">
            {count === null ? 'Counting…' : `${number(count)} image(s) match the current filters.`} Up to 1000 at once.
          </p>
        )}
        <Field label="What to do">
          <select value={action} onChange={(e) => setAction(e.target.value)}>
            <option value="addTags">Add tags</option>
            <option value="removeTags">Remove tags</option>
            <option value="folder">Move to a folder</option>
            <option value="access">Change access</option>
            <option value="delete">Move to the trash</option>
          </select>
        </Field>
        {(action === 'addTags' || action === 'removeTags') && (
          <Field label="Tags">
            <TagInput value={tags} onChange={setTags} suggestions={suggestions.tags} />
          </Field>
        )}
        {action === 'folder' && (
          <Field label="Folder" hint="Empty = top level. A new name makes a new folder.">
            <input list="bulk-folders" value={folder} onChange={(e) => setFolder(e.target.value)} placeholder="avatars/2026" />
            <datalist id="bulk-folders">
              {suggestions.folders.map((f) => (
                <option key={f} value={f} />
              ))}
            </datalist>
          </Field>
        )}
        {action === 'access' && (
          <Field label="Access" hint="Private images are delivered only through signed URLs.">
            <select value={access} onChange={(e) => setAccess(e.target.value)}>
              <option value="private">Private</option>
              <option value="public">Public</option>
            </select>
          </Field>
        )}
      </div>
    </Modal>
  );
}

export default function Library() {
  const { can } = useSession();
  const [params, setParams] = useSearchParams();
  const [showFilters, setShowFilters] = useState(() => FILTER_KEYS.slice(1).some((k) => params.get(k)));
  const [q, setQ] = useState(params.get('q') || '');
  const [selecting, setSelecting] = useState(false);
  const [selected, setSelected] = useState([]);
  const [bulk, setBulk] = useState(null);
  const suggestions = useSuggestions();

  const filters = useMemo(() => {
    const f = {};
    for (const k of FILTER_KEYS) if (params.get(k)) f[k] = params.get(k);
    return f;
  }, [params]);
  const sort = params.get('sort') || 'created_at';
  const order = params.get('order') || 'desc';
  const offset = Number(params.get('offset') || 0);

  const list = useLoad(() => get('/search', { ...filters, sort, order, offset, limit: LIMIT, thumb: THUMB }), [params.toString()]);
  useLiveRefresh(['image.', 'moderation.'], () => list.reload(true), 700);

  const set = (changes) => {
    const p = new URLSearchParams(params);
    for (const [k, v] of Object.entries(changes)) {
      if (v === '' || v === null || v === undefined || v === false) p.delete(k);
      else p.set(k, v);
    }
    if (!('offset' in changes)) p.delete('offset');
    setParams(p, { replace: true });
  };

  // search as you type (short pause)
  useEffect(() => {
    const t = setTimeout(() => {
      if ((params.get('q') || '') !== q) set({ q });
    }, 350);
    return () => clearTimeout(t);
  }, [q]); // eslint-disable-line react-hooks/exhaustive-deps

  const toggle = (id) => setSelected((s) => (s.includes(id) ? s.filter((x) => x !== id) : s.length >= 100 ? s : [...s, id]));
  const anyFilter = Object.keys(filters).length > 0;
  const bulkQuery = () => {
    const query = {};
    if (filters.folder) query.folder = filters.folder;
    if (filters.recursive) query.recursive = true;
    if (filters.tag) query.tag = filters.tag;
    if (filters.format) query.format = filters.format;
    if (filters.kind) query.kind = filters.kind;
    if (filters.access) query.access = filters.access;
    if (filters.moderation) query.moderation = filters.moderation;
    if (filters.q) query.q = filters.q;
    return query;
  };

  const d = list.data;
  return (
    <>
      <PageHead
        title="Library"
        subtitle={d ? `${number(d.total)} image${d.total === 1 ? '' : 's'}${anyFilter ? ' match' : ''}` : ' '}
        actions={
          can('write') && (
            <>
              {anyFilter && !selecting && (
                <Button icon={Layers} onClick={() => setBulk({ query: bulkQuery() })}>
                  Change all matching
                </Button>
              )}
              <Button
                icon={selecting ? X : CheckSquare}
                onClick={() => {
                  setSelecting(!selecting);
                  setSelected([]);
                }}
              >
                {selecting ? 'Done' : 'Select'}
              </Button>
            </>
          )
        }
      />
      <div className="toolbar">
        <label className="search input-with-button">
          <Search size={18} className="muted" aria-hidden="true" />
          <input type="search" value={q} onChange={(e) => setQ(e.target.value)} placeholder="Search id, name, folder, tag" aria-label="Search" />
        </label>
        <Button icon={Filter} onClick={() => setShowFilters(!showFilters)} aria-expanded={showFilters}>
          Filters{anyFilter ? ` (${Object.keys(filters).filter((k) => k !== 'q').length})` : ''}
        </Button>
        <select aria-label="Sort" value={`${sort}:${order}`} onChange={(e) => {
          const [s, o] = e.target.value.split(':');
          set({ sort: s === 'created_at' ? '' : s, order: o === 'desc' ? '' : o });
        }} style={{ width: 'auto' }}>
          <option value="created_at:desc">Newest</option>
          <option value="created_at:asc">Oldest</option>
          <option value="updated_at:desc">Recently changed</option>
          <option value="bytes:desc">Largest</option>
          <option value="bytes:asc">Smallest</option>
          <option value="id:asc">Id A–Z</option>
        </select>
      </div>
      {showFilters && (
        <div className="filters">
          <Field label="Folder">
            <input list="lib-folders" value={filters.folder || ''} onChange={(e) => set({ folder: e.target.value })} placeholder="any" />
            <datalist id="lib-folders">
              {suggestions.folders.map((f) => (
                <option key={f} value={f} />
              ))}
            </datalist>
          </Field>
          <Field label="Tag">
            <input list="lib-tags" value={filters.tag || ''} onChange={(e) => set({ tag: e.target.value })} placeholder="any" />
            <datalist id="lib-tags">
              {suggestions.tags.map((t) => (
                <option key={t} value={t} />
              ))}
            </datalist>
          </Field>
          <Field label="Text in the picture" hint="Read by OCR">
            <input value={filters.ocr || ''} onChange={(e) => set({ ocr: e.target.value })} placeholder="any" data-testid="filter-ocr" />
          </Field>
          <Field label="Kind">
            <select value={filters.kind || ''} onChange={(e) => set({ kind: e.target.value })} data-testid="filter-kind">
              <option value="">any</option>
              <option value="image">pictures</option>
              <option value="video">videos</option>
              <option value="audio">sounds</option>
            </select>
          </Field>
          <Field label="Format">
            <select value={filters.format || ''} onChange={(e) => set({ format: e.target.value })}>
              <option value="">any</option>
              {['jpeg', 'png', 'webp', 'avif', 'gif', 'pdf', 'tiff', 'heif', 'svg', 'mp4', 'mov', 'webm', 'mkv', 'mp3', 'm4a', 'wav', 'ogg', 'flac'].map((f) => (
                <option key={f}>{f}</option>
              ))}
            </select>
          </Field>
          <Field label="Access">
            <select value={filters.access || ''} onChange={(e) => set({ access: e.target.value })}>
              <option value="">any</option>
              <option value="public">public</option>
              <option value="private">private</option>
            </select>
          </Field>
          <Field label="Moderation">
            <select value={filters.moderation || ''} onChange={(e) => set({ moderation: e.target.value })}>
              <option value="">any</option>
              <option value="approved">approved</option>
              <option value="pending">pending</option>
              <option value="rejected">rejected</option>
            </select>
          </Field>
          <label className="row small">
            <input type="checkbox" checked={!!filters.recursive} onChange={(e) => set({ recursive: e.target.checked ? 'true' : '' })} />
            Include sub-folders
          </label>
          {anyFilter && (
            <Button small icon={RotateCw} onClick={() => { setQ(''); setParams(new URLSearchParams(), { replace: true }); }}>
              Clear filters
            </Button>
          )}
        </div>
      )}

      <ErrorBox error={list.error} retry={list.reload} />
      {!d && list.loading && <Spinner />}
      {d && d.images.length === 0 && (
        <Empty icon={Images} title={anyFilter ? 'Nothing matches' : 'No images yet'}>
          {anyFilter ? 'Try other filters.' : 'Upload some from the Upload page.'}
        </Empty>
      )}
      {d && d.images.length > 0 && (
        <div className="media-grid" aria-busy={list.loading}>
          {d.images.map((img) => (
            <ImageTile key={img.id} image={img} selecting={selecting} selected={selected.includes(img.id)} onToggle={toggle} />
          ))}
        </div>
      )}
      {d && <Pager offset={offset} limit={LIMIT} total={d.total} onChange={(o) => set({ offset: o || '' })} />}

      {selecting && (
        <div className="selection-bar">
          <span className="grow">{selected.length ? `${selected.length} selected` : 'Tap images to select (up to 100)'}</span>
          <Button small onClick={() => setSelected(d ? d.images.slice(0, 100).map((i) => i.id) : [])}>
            All on page
          </Button>
          <Button small disabled={!selected.length} onClick={() => setBulk({ ids: selected })}>
            Change…
          </Button>
        </div>
      )}

      {bulk && (
        <BulkDialog
          {...bulk}
          suggestions={suggestions}
          onClose={() => setBulk(null)}
          onDone={() => {
            setBulk(null);
            setSelected([]);
            setSelecting(false);
            list.reload(true);
            suggestions.reload();
          }}
        />
      )}
    </>
  );
}
