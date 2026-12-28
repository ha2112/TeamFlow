import React, { useEffect, useRef, useState } from 'react';
import { Lock, Mail, RefreshCw, Send, UserPlus } from 'lucide-react';
import { avatarTone, formatShortDate, initialsOf } from '../lib/protocol';

export default function DmView({
  currentUser,
  knownPeers,
  activePeerId,
  messages,
  unreadByPeer,
  onSelectPeer,
  onSendDm,
  onRefreshDm,
}) {
  const [manualId, setManualId] = useState('');
  const [text, setText] = useState('');
  const [sending, setSending] = useState(false);
  const bottomRef = useRef(null);

  const activePeer =
    knownPeers.find((p) => p.user_id === activePeerId) ||
    (activePeerId ? { user_id: activePeerId, username: `User #${activePeerId}` } : null);

  useEffect(() => {
    bottomRef.current?.scrollIntoView({ behavior: 'smooth' });
  }, [messages.length, activePeerId]);

  function openById(e) {
    e.preventDefault();
    const id = Number(manualId);
    if (!Number.isInteger(id) || id < 1 || id === currentUser?.user_id) return;
    onSelectPeer(id);
    setManualId('');
  }

  async function handleSubmit(e) {
    e.preventDefault();
    const trimmed = text.trim();
    if (!trimmed || !activePeerId) return;
    setSending(true);
    try {
      await onSendDm(activePeerId, trimmed);
      setText('');
    } finally {
      setSending(false);
    }
  }

  function handleKeyDown(e) {
    if (e.key === 'Enter' && !e.shiftKey) {
      e.preventDefault();
      handleSubmit(e);
    }
  }

  return (
    <div style={{ display: 'flex', flexDirection: 'column', height: '100%' }}>
      <div className="page-header">
        <div className="breadcrumb">
          <span>Workspace</span>
          <span>/</span>
          <span>Direct Messages</span>
        </div>
        <div className="page-title-row">
          <h1 className="page-title">Direct Messages</h1>
          {activePeer && (
            <button type="button" className="btn btn-secondary btn-sm" onClick={() => onRefreshDm(activePeer.user_id)}>
              <RefreshCw size={15} /> Sync history
            </button>
          )}
        </div>
      </div>

      <div className="page-content" style={{ display: 'flex', flexDirection: 'column', flex: 1, minHeight: 0 }}>
        <div className="dm-layout">
          <div className="dm-sidebar">
            <div className="dm-sidebar-head">
              <div className="sidebar-label" style={{ marginBottom: 10 }}>
                Open DM by User ID
              </div>
              <form onSubmit={openById} style={{ display: 'flex', gap: 8 }}>
                <input
                  className="input input-sm"
                  type="number"
                  min={1}
                  placeholder="User ID (e.g. 2)"
                  value={manualId}
                  onChange={(e) => setManualId(e.target.value)}
                />
                <button type="submit" className="btn btn-primary btn-sm" title="Open conversation">
                  <UserPlus size={15} />
                </button>
              </form>
            </div>

            <div className="dm-peer-list">
              <div className="sidebar-label" style={{ padding: '6px 10px 6px' }}>
                Teammates
              </div>
              {knownPeers.length === 0 ? (
                <div style={{ padding: 14, fontSize: 13.5, color: 'var(--ink-muted)' }}>
                  Enter a user ID above or join a shared project to see teammates here.
                </div>
              ) : (
                knownPeers.map((p) => {
                  const tone = avatarTone(p.user_id);
                  const unread = unreadByPeer[p.user_id] || 0;
                  return (
                    <button
                      key={p.user_id}
                      type="button"
                      className={`dm-peer-btn ${p.user_id === activePeerId ? 'active' : ''}`}
                      onClick={() => onSelectPeer(p.user_id)}
                    >
                      <span
                        className="avatar"
                        style={{ width: 34, height: 34, fontSize: 13, background: tone.bg, color: tone.fg }}
                      >
                        {initialsOf(p.username)}
                      </span>
                      <div style={{ minWidth: 0, flex: 1 }}>
                        <div style={{ fontSize: 14.5, overflow: 'hidden', textOverflow: 'ellipsis', whiteSpace: 'nowrap' }}>
                          {p.username}
                        </div>
                        <div className="mono" style={{ fontSize: 12, color: 'var(--ink-muted)' }}>
                          User #{p.user_id}
                        </div>
                      </div>
                      {unread > 0 && <span className="nav-badge">{unread}</span>}
                    </button>
                  );
                })
              )}
            </div>
          </div>

          <div style={{ display: 'flex', flexDirection: 'column', minHeight: 0 }}>
            {!activePeer ? (
              <div className="empty-state" style={{ margin: 'auto' }}>
                <Mail size={40} color="var(--ink-muted)" />
                <h3>Select a teammate</h3>
                <p>Private 1-to-1 conversations are delivered exclusively to sender and recipient (SEND_DM / DM_RECEIVED).</p>
              </div>
            ) : (
              <>
                <div className="chat-head">
                  <div style={{ display: 'flex', alignItems: 'center', gap: 9 }}>
                    <Lock size={16} color="var(--blue)" />
                    <strong>{activePeer.username}</strong>
                    <span className="mono" style={{ fontSize: 13, color: 'var(--ink-muted)' }}>
                      #{activePeer.user_id}
                    </span>
                  </div>
                  <span style={{ fontSize: 13, color: 'var(--ink-muted)' }}>Private 1-to-1 channel</span>
                </div>

                <div className="chat-messages">
                  {messages.length === 0 ? (
                    <div className="empty-state">
                      <h3>No messages with {activePeer.username} yet</h3>
                      <p>Send a private message below.</p>
                    </div>
                  ) : (
                    messages.map((m) => {
                      const isMine = currentUser && m.sender_id === currentUser.user_id;
                      const tone = avatarTone(m.sender_id);
                      return (
                        <div key={m.message_id} className={`chat-bubble-row ${isMine ? 'mine' : 'theirs'}`}>
                          <span
                            className="avatar"
                            title={m.sender}
                            style={{ width: 36, height: 36, fontSize: 13, background: tone.bg, color: tone.fg }}
                          >
                            {initialsOf(m.sender)}
                          </span>
                          <div className="chat-bubble-col">
                            <div className="chat-bubble-meta">
                              <span className="msg-author">{isMine ? `${m.sender} (You)` : m.sender}</span>
                              <span className="mono" style={{ fontSize: 11.5, color: 'var(--ink-muted)' }}>
                                #{m.message_id}
                              </span>
                              <span className="msg-time">{formatShortDate(m.created_at)}</span>
                            </div>
                            <div className="chat-bubble">{m.text}</div>
                          </div>
                        </div>
                      );
                    })
                  )}
                  <div ref={bottomRef} />
                </div>

                <form className="chat-composer" onSubmit={handleSubmit}>
                  <textarea
                    className="textarea"
                    rows={1}
                    maxLength={2000}
                    placeholder={`Message ${activePeer.username}...`}
                    value={text}
                    onChange={(e) => setText(e.target.value)}
                    onKeyDown={handleKeyDown}
                  />
                  <button type="submit" className="btn btn-primary" style={{ height: 44 }} disabled={sending || !text.trim()}>
                    <Send size={16} /> Send
                  </button>
                </form>
              </>
            )}
          </div>
        </div>
      </div>
    </div>
  );
}
