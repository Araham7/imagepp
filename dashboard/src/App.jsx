import { BrowserRouter, Navigate, Route, Routes } from 'react-router-dom';
import { EventsProvider, SessionProvider, useSession } from './session.jsx';
import { ConfirmProvider, Spinner, ToastProvider } from './ui.jsx';
import { Layout } from './layout.jsx';
import Login from './pages/Login.jsx';
import Home from './pages/Home.jsx';
import Library from './pages/Library.jsx';
import ImageDetail from './pages/ImageDetail.jsx';
import UploadPage from './pages/Upload.jsx';
import Moderation from './pages/Moderation.jsx';
import Organize from './pages/Organize.jsx';
import Trash from './pages/Trash.jsx';
import Playground from './pages/Playground.jsx';
import Presets from './pages/Presets.jsx';
import Watermarks from './pages/Watermarks.jsx';
import Webhooks from './pages/Webhooks.jsx';
import Keys from './pages/Keys.jsx';
import Usage from './pages/Usage.jsx';
import Audit from './pages/Audit.jsx';
import SettingsPage from './pages/Settings.jsx';
import Embed from './pages/Embed.jsx';
import { isEmbedded } from './api.js';
import Mappings from './pages/Mappings.jsx';
import Cdn from './pages/Cdn.jsx';
import VideoJobs from './pages/VideoJobs.jsx';

function Need({ perm, children }) {
  const { can } = useSession();
  if (perm && !can(perm)) return <Navigate to={can('read') ? '/' : can('moderate') ? '/moderation' : '/settings'} replace />;
  return children;
}

function Routed() {
  const { loading, me, can } = useSession();
  if (loading) return <div className="center-screen"><Spinner label="Loading" /></div>;
  if (!me && isEmbedded())
    return <div className="center-screen">The media library&apos;s session has ended. Close it and open it again.</div>;
  if (!me) return <Login />;
  // the Media Library widget: a popup for another site, without the dashboard around it
  if (window.location.pathname.replace(/\/+$/, '') === '/admin/embed')
    return can('read') ? <Embed /> : <div className="center-screen">This key may not read the library (needs 'read').</div>;
  return (
    <EventsProvider>
      <Layout>
        <Routes>
          <Route path="/" element={can('read') ? <Home /> : <Navigate to={can('moderate') ? '/moderation' : '/settings'} replace />} />
          <Route path="/library" element={<Need perm="read"><Library /></Need>} />
          <Route path="/images/:id" element={<Need perm="read"><ImageDetail /></Need>} />
          <Route path="/upload" element={<Need perm="upload"><UploadPage /></Need>} />
          <Route path="/moderation" element={<Need perm="moderate"><Moderation /></Need>} />
          <Route path="/organize" element={<Need perm="read"><Organize /></Need>} />
          <Route path="/trash" element={<Need perm="read"><Trash /></Need>} />
          <Route path="/playground" element={<Need perm="read"><Playground /></Need>} />
          <Route path="/presets" element={<Need perm="read"><Presets /></Need>} />
          <Route path="/mappings" element={<Need perm="read"><Mappings /></Need>} />
          <Route path="/video-jobs" element={<Need perm="read"><VideoJobs /></Need>} />
          <Route path="/cdn" element={<Need perm="admin"><Cdn /></Need>} />
          <Route path="/watermarks" element={<Need perm="admin"><Watermarks /></Need>} />
          <Route path="/webhooks" element={<Need perm="admin"><Webhooks /></Need>} />
          <Route path="/keys" element={<Need perm="admin"><Keys /></Need>} />
          <Route path="/usage" element={<Need perm="admin"><Usage /></Need>} />
          <Route path="/audit" element={<Need perm="admin"><Audit /></Need>} />
          <Route path="/settings" element={<SettingsPage />} />
          <Route path="*" element={<Navigate to="/" replace />} />
        </Routes>
      </Layout>
    </EventsProvider>
  );
}

export default function App() {
  return (
    <BrowserRouter basename="/admin">
      <ToastProvider>
        <ConfirmProvider>
          <SessionProvider>
            <Routed />
          </SessionProvider>
        </ConfirmProvider>
      </ToastProvider>
    </BrowserRouter>
  );
}
