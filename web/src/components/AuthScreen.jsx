import React, { useState } from 'react';
import { LogIn, Terminal, UserPlus, Wifi } from 'lucide-react';

export default function AuthScreen({
  connState,
  onLogin,
  onRegister,
  onPing,
  logOpen,
  onToggleLog,
  logCount,
}) {
  const [mode, setMode] = useState('login');
  const [username, setUsername] = useState('');
  const [password, setPassword] = useState('');
  const [busy, setBusy] = useState(false);
  const [error, setError] = useState('');
  const [notice, setNotice] = useState('');

  async function handleSubmit(e) {
    e.preventDefault();
    setError('');
    setNotice('');
    setBusy(true);
    try {
      if (mode === 'login') {
        await onLogin(username.trim(), password);
      } else {
        const res = await onRegister(username.trim(), password);
        setNotice(`Account created (user_id #${res.user_id}). Signing in...`);
        await onLogin(username.trim(), password);
      }
    } catch (err) {
      setError(`${err.code ? `[${err.code}] ` : ''}${err.message}`);
    } finally {
      setBusy(false);
    }
  }

  const dotClass =
    connState === 'connected' ? 'dot-green' : connState === 'reconnecting' || connState === 'connecting' ? 'dot-amber' : 'dot-red';

  return (
    <div className="auth-page">
      <div className="auth-card">
        <div className="auth-brand">
          <div className="brand-mark">T</div>
          <div>
            <div style={{ fontSize: 22, fontWeight: 700, color: 'var(--ink)' }}>TeamFlow</div>
          </div>
        </div>
        <p className="auth-subtitle">Project boards, timelines, team chat, file transfers, and video calls.</p>

        <div className="auth-tabs">
          <button
            type="button"
            className={`auth-tab ${mode === 'login' ? 'active' : ''}`}
            onClick={() => {
              setMode('login');
              setError('');
              setNotice('');
            }}
          >
            Sign in
          </button>
          <button
            type="button"
            className={`auth-tab ${mode === 'register' ? 'active' : ''}`}
            onClick={() => {
              setMode('register');
              setError('');
              setNotice('');
            }}
          >
            Create account
          </button>
        </div>

        {error && (
          <div className="banner banner-error" style={{ marginBottom: 14 }}>
            <span>{error}</span>
          </div>
        )}
        {notice && (
          <div className="banner banner-info" style={{ marginBottom: 14 }}>
            <span>{notice}</span>
          </div>
        )}

        <form onSubmit={handleSubmit} style={{ display: 'flex', flexDirection: 'column', gap: 14 }}>
          <div className="field">
            <label htmlFor="auth-username">Username</label>
            <input
              id="auth-username"
              className="input"
              type="text"
              autoComplete="username"
              placeholder="e.g. alice (3–32 chars, no spaces)"
              value={username}
              onChange={(e) => setUsername(e.target.value)}
              required
            />
          </div>

          <div className="field">
            <label htmlFor="auth-password">Password</label>
            <input
              id="auth-password"
              className="input"
              type="password"
              autoComplete={mode === 'login' ? 'current-password' : 'new-password'}
              placeholder="At least 8 characters"
              value={password}
              onChange={(e) => setPassword(e.target.value)}
              required
            />
          </div>

          <button type="submit" className="btn btn-primary" disabled={busy} style={{ width: '100%', height: 44, fontSize: 15 }}>
            {mode === 'login' ? <LogIn size={17} /> : <UserPlus size={17} />}
            {busy ? 'Working...' : mode === 'login' ? 'Sign in to TeamFlow' : 'Register & sign in'}
          </button>
        </form>

        <div
          style={{
            marginTop: 18,
            paddingTop: 14,
            borderTop: '1px solid var(--border)',
            display: 'flex',
            alignItems: 'center',
            justifyContent: 'space-between',
            gap: 8,
          }}
        >
          <button type="button" className="conn-pill" onClick={onPing} title="Send PING request">
            <span className={`dot ${dotClass}`} />
            <span>{connState}</span>
            <Wifi size={12} />
          </button>

          <button type="button" className={`log-toggle-btn ${logOpen ? 'active' : ''}`} onClick={onToggleLog}>
            <Terminal size={13} />
            <span>Protocol Log ({logCount})</span>
          </button>
        </div>
      </div>
    </div>
  );
}
