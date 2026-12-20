import { useState } from 'react';
import { Eye, EyeOff, LogIn } from 'lucide-react';
import { useSession } from '../session.jsx';
import { Button } from '../ui.jsx';

export default function Login() {
  const { login, message } = useSession();
  const [key, setKey] = useState('');
  const [show, setShow] = useState(false);
  const [busy, setBusy] = useState(false);
  const [error, setError] = useState('');

  const submit = async (e) => {
    e.preventDefault();
    setBusy(true);
    setError('');
    try {
      await login(key.trim());
      setKey('');
    } catch (err) {
      setError(err.message);
    } finally {
      setBusy(false);
    }
  };

  return (
    <div className="login">
      <form className="login-card" onSubmit={submit}>
        <div className="brand big">
          <span className="logo" aria-hidden="true" />
          <span>imagepp</span>
        </div>
        <p className="muted">Log in with your API_KEY, or an app key (appId:secret) that has the admin or moderate permission.</p>
        {message && !error && <p className="notice">{message}</p>}
        <label className="field">
          <span className="field-label">Key</span>
          <div className="input-with-button">
            <input
              type={show ? 'text' : 'password'}
              value={key}
              onChange={(e) => setKey(e.target.value)}
              autoComplete="current-password"
              autoCapitalize="off"
              spellCheck="false"
              placeholder="API_KEY or appId:secret"
              required
            />
            <button type="button" className="icon-btn" aria-label={show ? 'Hide key' : 'Show key'} onClick={() => setShow(!show)}>
              {show ? <EyeOff size={18} /> : <Eye size={18} />}
            </button>
          </div>
        </label>
        {error && (
          <p className="field-error" role="alert">
            {error}
          </p>
        )}
        <Button kind="primary" type="submit" busy={busy} icon={LogIn}>
          Log in
        </Button>
        <p className="muted tiny">The key is sent once; the browser keeps only a session cookie.</p>
      </form>
    </div>
  );
}
