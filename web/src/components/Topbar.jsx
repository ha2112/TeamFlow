import React, { useEffect, useRef, useState } from 'react';
import { Bell, Check, LogOut, Plus, Terminal, Video, Wifi, X } from 'lucide-react';
import { avatarTone, formatShortDate, initialsOf } from '../lib/protocol';

export default function Topbar({
  user,
  activeProject,
  connState,
  invitations,
  activeCall,
  logOpen,
  logCount,
  onOpenCreateTask,
  onPing,
  onRespondInvite,
  onJumpToCall,
  onToggleLog,
  onLogout,
}) {
  const [inviteOpen, setInviteOpen] = useState(false);
  const popRef = useRef(null);

  const pendingInvites = invitations.filter((i) => i.status === 'PENDING');

  useEffect(() => {
    function handleOutside(e) {
      if (popRef.current && !popRef.current.contains(e.target)) {
        setInviteOpen(false);
      }
    }
    if (inviteOpen) {
      document.addEventListener('mousedown', handleOutside);
      return () => document.removeEventListener('mousedown', handleOutside);
    }
  }, [inviteOpen]);

  const dotClass =
    connState === 'connected' ? 'dot-green' : connState === 'reconnecting' || connState === 'connecting' ? 'dot-amber' : 'dot-red';
  const tone = avatarTone(user?.user_id);

  return (
    <header className="topbar">
      <div className="topbar-left">
        <div className="brand">
          <div className="brand-mark">T</div>
          <span>TeamFlow</span>
        </div>

        <div className="topbar-divider" />

        {activeProject && (
          <button type="button" className="btn btn-primary btn-sm" onClick={onOpenCreateTask}>
            <Plus size={16} />
            Create
          </button>
        )}

        {activeProject && (
          <span style={{ fontSize: 14.5, fontWeight: 500, color: 'var(--ink-secondary)', overflow: 'hidden', textOverflow: 'ellipsis', whiteSpace: 'nowrap' }}>
            {activeProject.name}
          </span>
        )}
      </div>

      <div className="topbar-right">
        {activeCall && (
          <button
            type="button"
            className="btn btn-sm"
            style={{ background: 'var(--success-bg)', color: 'var(--done-fg)', borderColor: '#abf5d1' }}
            onClick={onJumpToCall}
          >
            <Video size={14} />
            Live Call #{activeCall.call_id}
          </button>
        )}

        <button type="button" className="conn-pill" onClick={onPing} title="Click to send PING frame">
          <span className={`dot ${dotClass}`} />
          <span style={{ textTransform: 'capitalize' }}>{connState}</span>
          <Wifi size={14} />
        </button>

        <div className="popover-anchor" ref={popRef}>
          <button
            type="button"
            className="btn btn-subtle btn-icon"
            onClick={() => setInviteOpen((v) => !v)}
            title="Project invitations"
          >
            <Bell size={19} />
            {pendingInvites.length > 0 && <span className="badge-count">{pendingInvites.length}</span>}
          </button>

          {inviteOpen && (
            <div className="popover">
              <div className="popover-head">
                <span>Invitations ({pendingInvites.length} pending)</span>
                <button type="button" className="btn btn-subtle btn-sm" onClick={() => setInviteOpen(false)}>
                  <X size={14} />
                </button>
              </div>
              {invitations.length === 0 ? (
                <div style={{ padding: 20, textAlign: 'center', fontSize: 13, color: 'var(--ink-muted)' }}>
                  No project invitations yet.
                </div>
              ) : (
                invitations.map((inv) => (
                  <div key={inv.invitation_id} className="invite-item">
                    <div style={{ display: 'flex', justifyContent: 'space-between', alignItems: 'center', gap: 8 }}>
                      <strong style={{ fontSize: 13 }}>{inv.project_name || `Project #${inv.project_id}`}</strong>
                      <span
                        className={`lozenge ${
                          inv.status === 'PENDING'
                            ? 'lozenge-progress'
                            : inv.status === 'ACCEPTED'
                            ? 'lozenge-done'
                            : 'lozenge-todo'
                        }`}
                      >
                        {inv.status}
                      </span>
                    </div>
                    <div style={{ fontSize: 12, color: 'var(--ink-muted)' }}>
                      Invited by <strong>{inv.inviter || `User #${inv.inviter_id}`}</strong>
                      {inv.created_at ? ` · ${formatShortDate(inv.created_at)}` : ''}
                    </div>
                    {inv.status === 'PENDING' && (
                      <div style={{ display: 'flex', gap: 6 }}>
                        <button
                          type="button"
                          className="btn btn-primary btn-sm"
                          onClick={() => onRespondInvite(inv.invitation_id, true)}
                        >
                          <Check size={13} /> Accept
                        </button>
                        <button
                          type="button"
                          className="btn btn-secondary btn-sm"
                          onClick={() => onRespondInvite(inv.invitation_id, false)}
                        >
                          <X size={13} /> Decline
                        </button>
                      </div>
                    )}
                  </div>
                ))
              )}
            </div>
          )}
        </div>

        <button
          type="button"
          className={`log-toggle-btn ${logOpen ? 'active' : ''}`}
          onClick={onToggleLog}
          title="Toggle M1/M2 Wire Protocol Log Console"
        >
          <Terminal size={16} />
          <span>Protocol Log</span>
          <span className="mono" style={{ opacity: 0.85 }}>
            ({logCount})
          </span>
        </button>

        {user && (
          <div className="user-chip">
            <span
              className="avatar"
              style={{ width: 28, height: 28, fontSize: 12, background: tone.bg, color: tone.fg }}
            >
              {initialsOf(user.username)}
            </span>
            <span className="user-chip-name">{user.username}</span>
            <span className="user-chip-id">#{user.user_id}</span>
          </div>
        )}

        <button type="button" className="btn btn-subtle btn-icon" onClick={onLogout} title="Log out">
          <LogOut size={18} />
        </button>
      </div>
    </header>
  );
}
