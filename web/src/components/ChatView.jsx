import React, { useEffect, useRef, useState } from 'react';
import { Hash, RefreshCw, Send, Users } from 'lucide-react';
import { avatarTone, formatShortDate, initialsOf } from '../lib/protocol';

export default function ChatView({ project, currentUser, members, messages, onSend, onRefresh }) {
  const [text, setText] = useState('');
  const [sending, setSending] = useState(false);
  const bottomRef = useRef(null);

  useEffect(() => {
    bottomRef.current?.scrollIntoView({ behavior: 'smooth' });
  }, [messages.length, project.project_id]);

  async function handleSubmit(e) {
    e.preventDefault();
    const trimmed = text.trim();
    if (!trimmed) return;
    setSending(true);
    try {
      await onSend(trimmed);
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
          <span>Projects</span>
          <span>/</span>
          <span>{project.name}</span>
        </div>
        <div className="page-title-row">
          <h1 className="page-title">Group Chat</h1>
          <div className="toolbar-group">
            <span className="lozenge lozenge-member">
              <Users size={13} /> {members.length} members
            </span>
            <button type="button" className="btn btn-secondary btn-sm" onClick={onRefresh}>
              <RefreshCw size={15} /> Sync history
            </button>
          </div>
        </div>
      </div>

      <div className="page-content" style={{ display: 'flex', flexDirection: 'column', flex: 1, minHeight: 0 }}>
        <div className="chat-layout">
          <div className="chat-head">
            <div style={{ display: 'flex', alignItems: 'center', gap: 8, fontWeight: 600 }}>
              <Hash size={17} color="var(--blue)" />
              <span>{project.name}</span>
            </div>
            <span style={{ fontSize: 13, color: 'var(--ink-muted)' }}>
              Project channel · SEND_CHAT / CHAT_MESSAGE_CREATED
            </span>
          </div>

          <div className="chat-messages">
            {messages.length === 0 ? (
              <div className="empty-state">
                <h3>Start the conversation</h3>
                <p>Messages here are persisted in SQLite and pushed in real time to every project member.</p>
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
              placeholder={`Message #${project.name} (Enter to send, Shift+Enter for newline)`}
              value={text}
              onChange={(e) => setText(e.target.value)}
              onKeyDown={handleKeyDown}
            />
            <button type="submit" className="btn btn-primary" style={{ height: 44 }} disabled={sending || !text.trim()}>
              <Send size={16} /> Send
            </button>
          </form>
        </div>
      </div>
    </div>
  );
}
