import React, { useEffect, useRef, useState } from 'react';
import {
  Download,
  FileText,
  MessageSquare,
  Paperclip,
  Save,
  Send,
  ShieldCheck,
  Upload,
  X,
} from 'lucide-react';
import { TASK_STATUSES, avatarTone, formatBytes, formatShortDate, initialsOf, statusMeta } from '../lib/protocol';
import { downloadFileFromServer, uploadFileToTask } from '../lib/fileTransfer';

export default function TaskDrawer({
  client,
  task,
  members,
  comments,
  files,
  onClose,
  onUpdateTask,
  onSetStatus,
  onAddComment,
  onFileUploaded,
  onNotify,
}) {
  const [title, setTitle] = useState(task.title);
  const [description, setDescription] = useState(task.description || '');
  const [assigneeId, setAssigneeId] = useState(task.assignee_id ? String(task.assignee_id) : '');
  const [startDate, setStartDate] = useState(task.start_date || '');
  const [dueDate, setDueDate] = useState(task.due_date || '');
  const [saving, setSaving] = useState(false);
  const [statusBusy, setStatusBusy] = useState(false);
  const [editError, setEditError] = useState('');

  const [commentText, setCommentText] = useState('');
  const [commentBusy, setCommentBusy] = useState(false);

  const [uploadState, setUploadState] = useState(null);
  const [downloadState, setDownloadState] = useState(null); // { fileId, percent, phase, socket }
  const uploadAbortRef = useRef(null);
  const fileInputRef = useRef(null);

  // Sync form fields when the selected task changes or updates externally.
  useEffect(() => {
    setTitle(task.title);
    setDescription(task.description || '');
    setAssigneeId(task.assignee_id ? String(task.assignee_id) : '');
    setStartDate(task.start_date || '');
    setDueDate(task.due_date || '');
    setEditError('');
  }, [task.task_id, task.version, task.title, task.description, task.assignee_id, task.start_date, task.due_date]);

  const dirty =
    title !== task.title ||
    description !== (task.description || '') ||
    assigneeId !== (task.assignee_id ? String(task.assignee_id) : '') ||
    startDate !== (task.start_date || '') ||
    dueDate !== (task.due_date || '');

  async function saveChanges() {
    setEditError('');
    const patch = {};
    if (title !== task.title) patch.title = title.trim();
    if (description !== (task.description || '')) patch.description = description;
    const nextAssignee = assigneeId ? Number(assigneeId) : null;
    if (nextAssignee !== (task.assignee_id ?? null)) patch.assignee_id = nextAssignee;
    const nextStart = startDate || null;
    if (nextStart !== (task.start_date ?? null)) patch.start_date = nextStart;
    const nextDue = dueDate || null;
    if (nextDue !== (task.due_date ?? null)) patch.due_date = nextDue;

    if (Object.keys(patch).length === 0) return;

    setSaving(true);
    try {
      await onUpdateTask(task, patch);
    } catch (err) {
      setEditError(`${err.code ? `[${err.code}] ` : ''}${err.message}`);
    } finally {
      setSaving(false);
    }
  }

  async function changeStatus(nextStatus) {
    if (nextStatus === task.status) return;
    setEditError('');
    setStatusBusy(true);
    try {
      await onSetStatus(task, nextStatus);
    } catch (err) {
      setEditError(`${err.code ? `[${err.code}] ` : ''}${err.message}`);
    } finally {
      setStatusBusy(false);
    }
  }

  async function submitComment(e) {
    e.preventDefault();
    const text = commentText.trim();
    if (!text) return;
    setCommentBusy(true);
    try {
      await onAddComment(task.task_id, text);
      setCommentText('');
    } catch (err) {
      onNotify(`[${err.code || 'ERROR'}] ${err.message}`, 'error');
    } finally {
      setCommentBusy(false);
    }
  }

  async function handleFileSelect(e) {
    const file = e.target.files?.[0];
    e.target.value = '';
    if (!file) return;

    const controller = new AbortController();
    uploadAbortRef.current = controller;
    setUploadState({ fileName: file.name, phase: 'hashing', percent: 0, sent: 0, total: file.size });
    try {
      const uploaded = await uploadFileToTask(client, task.task_id, file, {
        signal: controller.signal,
        onProgress: (p) => setUploadState({ fileName: file.name, ...p }),
      });
      onFileUploaded(task.task_id, uploaded);
      onNotify(`Uploaded ${file.name} (SHA-256 verified over separate file socket)`, 'success');
    } catch (err) {
      if (err.code === 'CANCELLED') {
        onNotify('Upload cancelled (CANCEL_UPLOAD sent)', 'info');
      } else {
        onNotify(`[${err.code || 'UPLOAD_ERROR'}] ${err.message}`, 'error');
      }
    } finally {
      uploadAbortRef.current = null;
      setUploadState(null);
    }
  }

  async function handleDownload(fileMeta) {
    setDownloadState({ fileId: fileMeta.file_id, percent: 0, phase: 'requesting' });
    try {
      const res = await downloadFileFromServer(client, fileMeta, {
        onProgress: (p) => setDownloadState({ fileId: fileMeta.file_id, ...p }),
      });
      onNotify(`Downloaded ${res.name} (SHA-256 verified)`, 'success');
    } catch (err) {
      onNotify(`[${err.code || 'DOWNLOAD_ERROR'}] ${err.message}`, 'error');
    } finally {
      setDownloadState(null);
    }
  }

  function uploaderName(f) {
    if (f.uploader) return f.uploader;
    const m = members.find((mem) => mem.user_id === f.uploader_id);
    return m ? m.username : `User #${f.uploader_id}`;
  }

  return (
    <div className="drawer-backdrop" onClick={onClose}>
      <aside className="drawer-panel" onClick={(e) => e.stopPropagation()}>
        <div className="drawer-head">
          <div style={{ display: 'flex', alignItems: 'center', gap: 10, flexWrap: 'wrap' }}>
            <span className="mono" style={{ fontWeight: 700, fontSize: 15, color: 'var(--blue)' }}>
              TF-{task.task_id}
            </span>
            <span className="lozenge lozenge-member">Sprint {task.sprint_num || 1}</span>
            <span className="version-pill">v{task.version}</span>
            <select
              className={`status-select status-tone-${statusMeta(task.status).tone}`}
              value={task.status}
              disabled={statusBusy}
              onChange={(e) => changeStatus(e.target.value)}
            >
              {TASK_STATUSES.map((s) => (
                <option key={s.id} value={s.id}>
                  {s.short}
                </option>
              ))}
            </select>
          </div>

          <button type="button" className="btn btn-subtle btn-sm" onClick={onClose}>
            <X size={16} />
          </button>
        </div>

        <div className="drawer-body">
          {editError && <div className="banner banner-error">{editError}</div>}

          <div className="field">
            <label htmlFor="drawer-title">Summary</label>
            <input
              id="drawer-title"
              className="input"
              style={{ fontWeight: 600, fontSize: 15 }}
              maxLength={120}
              value={title}
              onChange={(e) => setTitle(e.target.value)}
            />
          </div>

          <div className="field">
            <label htmlFor="drawer-desc">Description</label>
            <textarea
              id="drawer-desc"
              className="textarea"
              maxLength={1000}
              placeholder="Add a description..."
              value={description}
              onChange={(e) => setDescription(e.target.value)}
            />
          </div>

          <div className="meta-grid">
            <div className="field">
              <label htmlFor="drawer-assignee">Assignee</label>
              <select
                id="drawer-assignee"
                className="select select-sm"
                value={assigneeId}
                onChange={(e) => setAssigneeId(e.target.value)}
              >
                <option value="">Unassigned</option>
                {members.map((m) => (
                  <option key={m.user_id} value={String(m.user_id)}>
                    {m.username} (#{m.user_id})
                  </option>
                ))}
              </select>
            </div>

            <div className="field">
              <label>Created</label>
              <div style={{ fontSize: 13, color: 'var(--ink-secondary)', paddingTop: 5 }}>
                {formatShortDate(task.created_at)}
              </div>
            </div>

            <div className="field">
              <label htmlFor="drawer-start">Start date</label>
              <input
                id="drawer-start"
                className="input input-sm"
                type="date"
                value={startDate}
                onChange={(e) => setStartDate(e.target.value)}
              />
            </div>

            <div className="field">
              <label htmlFor="drawer-due">Due date</label>
              <input
                id="drawer-due"
                className="input input-sm"
                type="date"
                value={dueDate}
                onChange={(e) => setDueDate(e.target.value)}
              />
            </div>
          </div>

          {dirty && (
            <div style={{ display: 'flex', alignItems: 'center', justifyContent: 'flex-end', gap: 8 }}>
              <button
                type="button"
                className="btn btn-secondary btn-sm"
                onClick={() => {
                  setTitle(task.title);
                  setDescription(task.description || '');
                  setAssigneeId(task.assignee_id ? String(task.assignee_id) : '');
                  setStartDate(task.start_date || '');
                  setDueDate(task.due_date || '');
                }}
              >
                Discard
              </button>
              <button type="button" className="btn btn-primary btn-sm" disabled={saving || !title.trim()} onClick={saveChanges}>
                <Save size={13} />
                {saving ? 'Saving...' : `Save (v${task.version} → v${task.version + 1})`}
              </button>
            </div>
          )}

          {/* ---- Attachments over separate file socket ---- */}
          <div className="drawer-section">
            <div className="drawer-section-title">
              <span style={{ display: 'inline-flex', alignItems: 'center', gap: 6 }}>
                <Paperclip size={13} />
                Attachments ({files.length})
              </span>
              <div>
                <input ref={fileInputRef} type="file" style={{ display: 'none' }} onChange={handleFileSelect} />
                <button
                  type="button"
                  className="btn btn-secondary btn-sm"
                  disabled={Boolean(uploadState)}
                  onClick={() => fileInputRef.current?.click()}
                >
                  <Upload size={12} /> Attach file (≤ 10 MiB)
                </button>
              </div>
            </div>

            {uploadState && (
              <div className="file-row" style={{ flexDirection: 'column', alignItems: 'stretch', gap: 6 }}>
                <div style={{ display: 'flex', justifyContent: 'space-between', alignItems: 'center', gap: 8 }}>
                  <span style={{ fontSize: 12, fontWeight: 600 }}>
                    Uploading {uploadState.fileName} · {uploadState.phase}
                    {uploadState.socket ? ` (${uploadState.socket})` : ''}
                  </span>
                  <div style={{ display: 'flex', alignItems: 'center', gap: 8 }}>
                    <span className="mono" style={{ fontSize: 11 }}>
                      {uploadState.percent}%
                    </span>
                    <button
                      type="button"
                      className="btn btn-danger-subtle btn-sm"
                      style={{ height: 22 }}
                      onClick={() => uploadAbortRef.current?.abort()}
                    >
                      Cancel
                    </button>
                  </div>
                </div>
                <div className="progress-bar">
                  <div className="progress-fill" style={{ width: `${uploadState.percent}%` }} />
                </div>
              </div>
            )}

            {files.length === 0 ? (
              <div style={{ fontSize: 12, color: 'var(--ink-muted)' }}>
                No attachments yet. Uploads transfer over a separate TCP/TLS file socket with SHA-256 verification.
              </div>
            ) : (
              <div style={{ display: 'flex', flexDirection: 'column', gap: 6 }}>
                {files.map((f) => {
                  const isDownloading = downloadState?.fileId === f.file_id;
                  return (
                    <div key={f.file_id} className="file-row">
                      <FileText size={16} color="var(--blue)" style={{ flexShrink: 0 }} />
                      <div className="file-meta">
                        <div className="file-name" title={f.name}>
                          {f.name}
                        </div>
                        <div className="file-sub">
                          <span>#{f.file_id}</span>
                          <span>{formatBytes(f.size_bytes)}</span>
                          <span>by {uploaderName(f)}</span>
                          {f.hash && (
                            <span className="mono" title={`SHA-256: ${f.hash}`} style={{ display: 'inline-flex', alignItems: 'center', gap: 3 }}>
                              <ShieldCheck size={11} color="var(--success)" />
                              {f.hash.slice(0, 10)}…
                            </span>
                          )}
                        </div>
                        {isDownloading && (
                          <div className="progress-bar" style={{ marginTop: 5 }}>
                            <div className="progress-fill" style={{ width: `${downloadState.percent}%` }} />
                          </div>
                        )}
                      </div>
                      <button
                        type="button"
                        className="btn btn-secondary btn-sm"
                        disabled={Boolean(downloadState)}
                        onClick={() => handleDownload(f)}
                      >
                        <Download size={12} />
                        {isDownloading ? `${downloadState.percent}%` : 'Download'}
                      </button>
                    </div>
                  );
                })}
              </div>
            )}
          </div>

          {/* ---- Comments ---- */}
          <div className="drawer-section">
            <div className="drawer-section-title">
              <span style={{ display: 'inline-flex', alignItems: 'center', gap: 6 }}>
                <MessageSquare size={13} />
                Comments ({comments.length})
              </span>
            </div>

            {comments.length === 0 ? (
              <div style={{ fontSize: 12, color: 'var(--ink-muted)' }}>No comments on this issue yet.</div>
            ) : (
              <div style={{ display: 'flex', flexDirection: 'column', gap: 12 }}>
                {comments.map((c) => {
                  const tone = avatarTone(c.author_id);
                  return (
                    <div key={c.comment_id} className="msg-row">
                      <span className="avatar" style={{ width: 32, height: 32, fontSize: 12, background: tone.bg, color: tone.fg }}>
                        {initialsOf(c.author)}
                      </span>
                      <div className="msg-body">
                        <div className="msg-meta">
                          <span className="msg-author">{c.author}</span>
                          <span className="msg-time">{formatShortDate(c.created_at)}</span>
                        </div>
                        <div className="msg-text">{c.text}</div>
                      </div>
                    </div>
                  );
                })}
              </div>
            )}

            <form onSubmit={submitComment} style={{ display: 'flex', gap: 8, marginTop: 6 }}>
              <input
                className="input input-sm"
                placeholder="Add a comment..."
                maxLength={2000}
                value={commentText}
                onChange={(e) => setCommentText(e.target.value)}
              />
              <button type="submit" className="btn btn-primary btn-sm" disabled={commentBusy || !commentText.trim()}>
                <Send size={12} /> Post
              </button>
            </form>
          </div>
        </div>
      </aside>
    </div>
  );
}
