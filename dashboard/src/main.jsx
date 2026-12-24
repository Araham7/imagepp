import { StrictMode } from 'react';
import { createRoot } from 'react-dom/client';
import App from './App.jsx';
import { setEmbedToken } from './api.js';
import './styles.css';

// the Media Library widget inline (an iframe in another site): its token comes in the URL's #fragment
// (never sent to a server, never in logs); keep it in memory and take it out of the address
{
  const m = /(?:^#|&)token=([A-Za-z0-9_-]+)/.exec(window.location.hash);
  if (m && window.location.pathname.replace(/\/+$/, '') === '/admin/embed') {
    setEmbedToken(m[1]);
    window.history.replaceState(null, '', window.location.pathname + window.location.search);
  }
}

createRoot(document.getElementById('root')).render(
  <StrictMode>
    <App />
  </StrictMode>,
);
