import { useMemo, useState } from 'react';
import { Link } from 'react-router-dom';
import { Folder, FolderInput, Pencil, Tag, Trash2 } from 'lucide-react';
import { del, get, post } from '../api.js';
import { useLiveRefresh, useSession } from '../session.jsx';
import { Button, Card, Empty, ErrorBox, Field, Modal, PageHead, Spinner, useConfirm, useLoad, useToast } from '../ui.jsx';
import { number } from '../util.js';

function RenameDialog({ title, label, hint, initial, onClose, onSave }) {
  const [value, setValue] = useState(initial);
  const [busy, setBusy] = useState(false);
  return (
    <Modal
      title={title}
      onClose={onClose}
      footer={
        <>
          <Button onClick={onClose}>Cancel</Button>
          <Button
            kind="primary"
            busy={busy}
            disabled={!value.trim() || value.trim() === initial}
            onClick={async () => {
              setBusy(true);
              await onSave(value.trim());
              setBusy(false);
            }}
          >
            Save
          </Button>
        </>
      }
    >
      <Field label={label} hint={hint}>
        <input value={value} onChange={(e) => setValue(e.target.value)} autoCapitalize="off" />
      </Field>
    </Modal>
  );
}

function Folders() {
  const toast = useToast();
  const { can } = useSession();
  const [filter, setFilter] = useState('');
  const [moving, setMoving] = useState(null);
  const list = useLoad(() => get('/folders'), []);
  useLiveRefresh(['image.'], () => list.reload(true), 1000);
  const rows = useMemo(() => {
    const f = (list.data ? list.data.folders : []).filter((x) => !filter || x.path.includes(filter.toLowerCase()));
    return f.sort((a, b) => a.path.localeCompare(b.path));
  }, [list.data, filter]);

  return (
    <Card
      title="Folders"
      actions={<input type="search" placeholder="Find a folder" value={filter} onChange={(e) => setFilter(e.target.value)} style={{ width: '12rem' }} aria-label="Find a folder" />}
    >
      <p className="muted small">Folders exist through their images: to make one, upload into it or move images there. Renaming moves everything inside, sub-folders too.</p>
      <ErrorBox error={list.error} retry={list.reload} />
      {list.loading && !list.data && <Spinner />}
      {list.data && (
        <div className="list">
          <div className="tree-row">
            <Folder size={18} className="muted" aria-hidden="true" />
            <Link className="grow" to="/library?folder=">
              (top level)
            </Link>
            <span className="muted small">{number(list.data.topLevelImages)} images</span>
          </div>
          {rows.length === 0 && <p className="muted">No folders yet.</p>}
          {rows.map((f) => {
            const depth = f.path.split('/').length - 1;
            return (
              <div className="tree-row" key={f.path} style={{ paddingLeft: depth * 18 }}>
                <Folder size={18} className="muted" aria-hidden="true" />
                <Link className="grow ellipsis" to={'/library?folder=' + encodeURIComponent(f.path) + '&recursive=true'}>
                  {depth ? f.path.split('/').pop() : f.path}
                </Link>
                <span className="muted small" title="in this folder / with sub-folders">
                  {number(f.images)}
                  {f.total !== f.images ? ` / ${number(f.total)}` : ''}
                </span>
                {can('write') && <Button small icon={FolderInput} aria-label={'Rename or move ' + f.path} onClick={() => setMoving(f.path)} />}
              </div>
            );
          })}
        </div>
      )}
      {moving && (
        <RenameDialog
          title="Rename or move folder"
          label="New path"
          hint="e.g. archive/2025 moves it under archive/."
          initial={moving}
          onClose={() => setMoving(null)}
          onSave={async (to) => {
            try {
              const r = await post('/folders/move', { from: moving, to });
              toast.ok(`${number(r.moved ?? 0)} image(s) moved to ${to}/`);
              setMoving(null);
              list.reload(true);
            } catch (e) {
              toast.error(e);
            }
          }}
        />
      )}
    </Card>
  );
}

function Tags() {
  const toast = useToast();
  const confirm = useConfirm();
  const { can } = useSession();
  const [filter, setFilter] = useState('');
  const [renaming, setRenaming] = useState(null);
  const list = useLoad(() => get('/tags'), []);
  useLiveRefresh(['image.'], () => list.reload(true), 1000);
  const rows = (list.data ? list.data.tags : []).filter((t) => !filter || t.tag.includes(filter.toLowerCase()));

  return (
    <Card
      title="Tags"
      actions={<input type="search" placeholder="Find a tag" value={filter} onChange={(e) => setFilter(e.target.value)} style={{ width: '12rem' }} aria-label="Find a tag" />}
    >
      <ErrorBox error={list.error} retry={list.reload} />
      {list.loading && !list.data && <Spinner />}
      {list.data && rows.length === 0 && <Empty icon={Tag} title="No tags" />}
      <div className="list">
        {rows.map((t) => (
          <div className="tree-row" key={t.tag}>
            <Tag size={16} className="muted" aria-hidden="true" />
            <Link className="grow ellipsis" to={'/library?tag=' + encodeURIComponent(t.tag)}>
              {t.tag}
            </Link>
            <span className="muted small">{number(t.images)}</span>
            {can('write') && (
              <>
                <Button small icon={Pencil} aria-label={'Rename ' + t.tag} onClick={() => setRenaming(t.tag)} />
                <Button
                  small
                  kind="danger-ghost"
                  icon={Trash2}
                  aria-label={'Remove tag ' + t.tag}
                  onClick={async () => {
                    if (!(await confirm({ title: `Remove “${t.tag}”?`, message: `The tag is taken off ${t.images} image(s). The images stay.`, confirm: 'Remove', danger: true }))) return;
                    try {
                      const r = await del('/tags/' + encodeURIComponent(t.tag));
                      toast.ok(`Removed from ${r.changed} image(s)`);
                      list.reload(true);
                    } catch (e) {
                      toast.error(e);
                    }
                  }}
                />
              </>
            )}
          </div>
        ))}
      </div>
      {renaming && (
        <RenameDialog
          title="Rename tag"
          label="New name"
          hint="If the new tag already exists, the two are merged."
          initial={renaming}
          onClose={() => setRenaming(null)}
          onSave={async (to) => {
            try {
              const r = await post('/tags/rename', { from: renaming, to });
              toast.ok(`Renamed on ${r.changed} image(s)`);
              setRenaming(null);
              list.reload(true);
            } catch (e) {
              toast.error(e);
            }
          }}
        />
      )}
    </Card>
  );
}

export default function Organize() {
  return (
    <>
      <PageHead title="Folders & tags" />
      <div className="grid-2">
        <Folders />
        <Tags />
      </div>
    </>
  );
}
