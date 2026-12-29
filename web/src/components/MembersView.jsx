import React, { useState } from 'react';
import { Mail, RefreshCw, UserMinus, UserPlus } from 'lucide-react';
import { avatarTone, initialsOf } from '../lib/protocol';

export default function MembersView({ project, currentUser, members, onInvite, onRemoveMember, onRefresh, onOpenDm }) {
  const [target, setTarget] = useState('');
  const [busy, setBusy] = useState(false);
  const [removingId, setRemovingId] = useState(null);
  const [error, setError] = useState('');
  const [okMsg, setOkMsg] = useState('');

  const isOwner = project.member_role === 'OWNER';

  async function submitInvite(e) {
    e.preventDefault();
    setError('');
    setOkMsg('');
    const val = target.trim();
    if (!val) {
      setError('Enter a user ID or username to invite.');
      return;
    }
    setBusy(true);
    try {
      const res = await onInvite(val);
      const label = /^\d+$/.test(val) ? `user #${val}` : `"${val}"`;
      setOkMsg(`Invitation #${res.invitation_id} sent to ${label} (status: ${res.status}).`);
      setTarget('');
    } catch (err) {
      setError(`${err.code ? `[${err.code}] ` : ''}${err.message}`);
    } finally {
      setBusy(false);
    }
  }

  async function handleKick(member) {
    if (!onRemoveMember) return;
    if (!window.confirm(`Remove ${member.username} from "${project.name}"? Any tasks assigned to them will be unassigned.`)) {
      return;
    }
    setError('');
    setOkMsg('');
    setRemovingId(member.user_id);
    try {
      const res = await onRemoveMember(member.user_id);
      const extra = res?.unassigned_tasks
        ? ` (${res.unassigned_tasks} task${res.unassigned_tasks > 1 ? 's' : ''} unassigned)`
        : '';
      setOkMsg(`Removed ${member.username} from ${project.name}${extra}.`);
    } catch (err) {
      setError(`${err.code ? `[${err.code}] ` : ''}${err.message}`);
    } finally {
      setRemovingId(null);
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
            <RefreshCw size={15} /> Refresh
          </button>
        </div>
      </div>

      <div className="page-content" style={{ maxWidth: 900 }}>
        {isOwner && (
          <div
            style={{
              padding: 20,
              marginBottom: 22,
              border: '1px solid var(--border)',
              borderRadius: 'var(--radius-md)',
              background: '#fafbfc',
            }}
          >
            <div style={{ fontWeight: 600, fontSize: 16, marginBottom: 5 }}>Invite member to {project.name}</div>
            <div style={{ fontSize: 13.5, color: 'var(--ink-muted)', marginBottom: 14 }}>
              Only the project owner can send invitations (INVITE_MEMBER by user ID or username). The invitee receives a
              real-time INVITATION_CREATED notification.
            </div>
            {error && <div className="banner banner-error">{error}</div>}
            {okMsg && <div className="banner banner-info">{okMsg}</div>}
            <form onSubmit={submitInvite} style={{ display: 'flex', gap: 10, alignItems: 'center' }}>
              <input
                className="input input-sm"
                style={{ maxWidth: 280 }}
                type="text"
                maxLength={32}
                placeholder="User ID (e.g. 3) or username"
                value={target}
                onChange={(e) => setTarget(e.target.value)}
                required
              />
              <button type="submit" className="btn btn-primary btn-sm" disabled={busy || !target.trim()}>
                <UserPlus size={15} /> {busy ? 'Sending...' : 'Send invitation'}
              </button>
            </form>
          </div>
        )}

        <div className="table-wrap">
          <table className="data-table">
            <thead>
              <tr>
                <th>Member</th>
                <th style={{ width: 120 }}>User ID</th>
                <th style={{ width: 130 }}>Role</th>
                <th style={{ width: 230 }}>Action</th>
              </tr>
            </thead>
            <tbody>
              {members.map((m) => {
                const tone = avatarTone(m.user_id);
                const isMe = m.user_id === currentUser?.user_id;
                const canRemove = isOwner && !isMe && m.member_role !== 'OWNER';
                return (
                  <tr key={m.user_id}>
                    <td>
                      <div style={{ display: 'flex', alignItems: 'center', gap: 12 }}>
                        <span className="avatar" style={{ width: 34, height: 34, fontSize: 13, background: tone.bg, color: tone.fg }}>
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
                      <div style={{ display: 'flex', alignItems: 'center', gap: 8 }}>
                        {!isMe && (
                          <button type="button" className="btn btn-secondary btn-sm" onClick={() => onOpenDm(m.user_id)}>
                            <Mail size={14} /> Message
                          </button>
                        )}
                        {canRemove && (
                          <button
                            type="button"
                            className="btn btn-danger-subtle btn-sm"
                            disabled={removingId === m.user_id}
                            onClick={() => handleKick(m)}
                          >
                            <UserMinus size={14} /> {removingId === m.user_id ? 'Removing...' : 'Remove'}
                          </button>
                        )}
                      </div>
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
