import React, { useState } from 'react';
import { Mail, RefreshCw, UserPlus } from 'lucide-react';
import { avatarTone, initialsOf } from '../lib/protocol';

export default function MembersView({ project, currentUser, members, onInvite, onRefresh, onOpenDm }) {
  const [userId, setUserId] = useState('');
  const [busy, setBusy] = useState(false);
  const [error, setError] = useState('');
  const [okMsg, setOkMsg] = useState('');

  const isOwner = project.member_role === 'OWNER';

  async function submitInvite(e) {
    e.preventDefault();
    setError('');
    setOkMsg('');
    const id = Number(userId);
    if (!Number.isInteger(id) || id < 1) {
      setError('Enter a valid positive integer user_id.');
      return;
    }
    setBusy(true);
    try {
      const res = await onInvite(id);
      setOkMsg(`Invitation #${res.invitation_id} sent to user #${id} (status: ${res.status}).`);
      setUserId('');
    } catch (err) {
      setError(`${err.code ? `[${err.code}] ` : ''}${err.message}`);
    } finally {
      setBusy(false);
    }
  }

  return (
    <div style={{ display: 'flex', flexDirection: 'column', height: '100%' }}>
      <div className="page-header">
        <div className="breadcrumb">
          <span>Projects</span>
          <span>/</span>
          <span>{project.name}</span>
        </div>
        <div className="page-title-row">
          <h1 className="page-title">Members</h1>
          <button type="button" className="btn btn-secondary btn-sm" onClick={onRefresh}>
            <RefreshCw size={13} /> Refresh
          </button>
        </div>
      </div>

      <div className="page-content" style={{ maxWidth: 840 }}>
        {isOwner && (
          <div
            style={{
              padding: 16,
              marginBottom: 18,
              border: '1px solid var(--border)',
              borderRadius: 'var(--radius-md)',
              background: '#fafbfc',
            }}
          >
            <div style={{ fontWeight: 600, fontSize: 14, marginBottom: 4 }}>Invite member to {project.name}</div>
            <div style={{ fontSize: 12, color: 'var(--ink-muted)', marginBottom: 12 }}>
              Only the project owner can send invitations (INVITE_MEMBER). The invitee receives a real-time
              INVITATION_CREATED event.
            </div>
            {error && <div className="banner banner-error">{error}</div>}
            {okMsg && <div className="banner banner-info">{okMsg}</div>}
            <form onSubmit={submitInvite} style={{ display: 'flex', gap: 8, alignItems: 'center' }}>
              <input
                className="input input-sm"
                style={{ maxWidth: 220 }}
                type="number"
                min={1}
                placeholder="Target user_id (e.g. 2)"
                value={userId}
                onChange={(e) => setUserId(e.target.value)}
                required
              />
              <button type="submit" className="btn btn-primary btn-sm" disabled={busy || !userId}>
                <UserPlus size={13} /> {busy ? 'Sending...' : 'Send invitation'}
              </button>
            </form>
          </div>
        )}

        <div className="table-wrap">
          <table className="data-table">
            <thead>
              <tr>
                <th>Member</th>
                <th style={{ width: 110 }}>User ID</th>
                <th style={{ width: 120 }}>Role</th>
                <th style={{ width: 140 }}>Action</th>
              </tr>
            </thead>
            <tbody>
              {members.map((m) => {
                const tone = avatarTone(m.user_id);
                const isMe = m.user_id === currentUser?.user_id;
                return (
                  <tr key={m.user_id}>
                    <td>
                      <div style={{ display: 'flex', alignItems: 'center', gap: 10 }}>
                        <span className="avatar" style={{ width: 28, height: 28, fontSize: 11, background: tone.bg, color: tone.fg }}>
                          {initialsOf(m.username)}
                        </span>
                        <span style={{ fontWeight: 600 }}>
                          {m.username} {isMe ? '(You)' : ''}
                        </span>
                      </div>
                    </td>
                    <td className="mono" style={{ color: 'var(--ink-muted)' }}>
                      #{m.user_id}
                    </td>
                    <td>
                      <span className={`lozenge ${m.member_role === 'OWNER' ? 'lozenge-owner' : 'lozenge-member'}`}>
                        {m.member_role}
                      </span>
                    </td>
                    <td>
                      {!isMe && (
                        <button type="button" className="btn btn-secondary btn-sm" onClick={() => onOpenDm(m.user_id)}>
                          <Mail size={12} /> Message
                        </button>
                      )}
                    </td>
                  </tr>
                );
              })}
            </tbody>
          </table>
        </div>
      </div>
    </div>
  );
}
