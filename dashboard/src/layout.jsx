import { useEffect, useState } from 'react';
import { NavLink, useLocation } from 'react-router-dom';
import {
  Activity, BarChart3, Clapperboard, Cloud, Droplets, Link2, FolderTree, Home, Images, KeyRound, LogOut, Menu, ScrollText, Settings,
  ShieldCheck, SlidersHorizontal, Trash2, Upload, Wand2, Webhook, X,
} from 'lucide-react';
import { useEvents, useLiveRefresh, useSession } from './session.jsx';
import { get } from './api.js';

export const NAV = [
  { to: '/', label: 'Home', icon: Home, need: 'read', end: true },
  { to: '/library', label: 'Library', icon: Images, need: 'read' },
  { to: '/upload', label: 'Upload', icon: Upload, need: 'upload' },
  { to: '/moderation', label: 'Moderation', icon: ShieldCheck, need: 'moderate', badge: 'pending' },
  { to: '/organize', label: 'Folders & tags', icon: FolderTree, need: 'read' },
  { to: '/trash', label: 'Trash', icon: Trash2, need: 'read' },
  { to: '/playground', label: 'Playground', icon: Wand2, need: 'read' },
  { to: '/presets', label: 'Presets & transforms', icon: SlidersHorizontal, need: 'read' },
  { to: '/mappings', label: 'Upload mappings', icon: Link2, need: 'read' },
  { to: '/video-jobs', label: 'Video jobs', icon: Clapperboard, need: 'read' },
  { to: '/watermarks', label: 'Watermarks', icon: Droplets, need: 'admin' },
  { to: '/webhooks', label: 'Webhooks', icon: Webhook, need: 'admin' },
  { to: '/keys', label: 'API keys', icon: KeyRound, need: 'admin' },
  { to: '/cdn', label: 'CDN', icon: Cloud, need: 'admin' },
  { to: '/usage', label: 'Usage', icon: BarChart3, need: 'admin' },
  { to: '/audit', label: 'Audit log', icon: ScrollText, need: 'admin' },
  { to: '/settings', label: 'Settings', icon: Settings, need: null },
];

function usePending() {
  const { can } = useSession();
  const [pending, setPending] = useState(0);
  const load = () => {
    if (!can('moderate')) return;
    get('/moderation', { status: 'pending', limit: 1 })
      .then((d) => setPending(d.total || 0))
      .catch(() => {});
  };
  useEffect(load, []); // eslint-disable-line react-hooks/exhaustive-deps
  useLiveRefresh(['moderation.', 'image.'], load, 800);
  return pending;
}

function NavItem({ item, pending, onClick }) {
  const Icon = item.icon;
  return (
    <NavLink to={item.to} end={item.end} className={({ isActive }) => 'nav-item' + (isActive ? ' active' : '')} onClick={onClick}>
      <Icon size={19} aria-hidden="true" />
      <span>{item.label}</span>
      {item.badge === 'pending' && pending > 0 && <span className="nav-badge">{pending}</span>}
    </NavLink>
  );
}

export function Layout({ children }) {
  const { me, can, logout, system } = useSession();
  const { connected } = useEvents();
  const [more, setMore] = useState(false);
  const pending = usePending();
  const location = useLocation();
  const items = NAV.filter((i) => !i.need || can(i.need));
  useEffect(() => setMore(false), [location.pathname]);

  // phones: four tabs + "More"
  const tabs = items.filter((i) => ['/', '/library', '/upload', '/moderation'].includes(i.to)).slice(0, 4);
  const rest = items.filter((i) => !tabs.includes(i));

  return (
    <div className="shell">
      <aside className="sidebar">
        <div className="brand">
          <span className="logo" aria-hidden="true" />
          <span>imagepp</span>
        </div>
        <nav aria-label="Main">
          {items.map((i) => (
            <NavItem key={i.to} item={i} pending={pending} />
          ))}
        </nav>
        <div className="sidebar-foot">
          <div className="who">
            <span className={'dot ' + (connected ? 'on' : 'off')} title={connected ? 'Live updates on' : 'Live updates off'} />
            <span className="who-name">{me.name}</span>
          </div>
          <button className="nav-item" onClick={logout}>
            <LogOut size={19} aria-hidden="true" />
            <span>Log out</span>
          </button>
          {system && <p className="muted tiny">v{system.version}</p>}
        </div>
      </aside>

      <header className="topbar">
        <div className="brand">
          <span className="logo" aria-hidden="true" />
          <span>imagepp</span>
        </div>
        <span className={'dot ' + (connected ? 'on' : 'off')} title={connected ? 'Live updates on' : 'Live updates off'}>
          <Activity size={12} aria-hidden="true" />
        </span>
      </header>

      <main className="content">{children}</main>

      <nav className="tabbar" aria-label="Main">
        {tabs.map((i) => (
          <NavItem key={i.to} item={i} pending={pending} />
        ))}
        <button className={'nav-item' + (more ? ' active' : '')} onClick={() => setMore(true)} aria-haspopup="dialog">
          <Menu size={19} aria-hidden="true" />
          <span>More</span>
        </button>
      </nav>

      {more && (
        <div className="modal-backdrop" onMouseDown={(e) => e.target === e.currentTarget && setMore(false)}>
          <div className="modal sheet-menu" role="dialog" aria-modal="true" aria-label="More">
            <header className="modal-head">
              <h2>{me.name}</h2>
              <button className="icon-btn" aria-label="Close" onClick={() => setMore(false)}>
                <X size={18} />
              </button>
            </header>
            <div className="menu-grid">
              {rest.map((i) => (
                <NavItem key={i.to} item={i} pending={pending} />
              ))}
              <button className="nav-item" onClick={logout}>
                <LogOut size={19} aria-hidden="true" />
                <span>Log out</span>
              </button>
            </div>
          </div>
        </div>
      )}
    </div>
  );
}
