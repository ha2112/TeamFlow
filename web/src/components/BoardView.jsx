import React, { useMemo, useState } from 'react';
import {
  AlertTriangle,
  ArrowLeft,
  ArrowRight,
  Calendar,
  Kanban,
  List,
  Plus,
  RefreshCw,
  Search,
} from 'lucide-react';
import { TASK_STATUSES, avatarTone, initialsOf, statusMeta } from '../lib/protocol';

const STATUS_LOZENGE = {
  NOT_STARTED: 'lozenge-todo',
  IN_PROGRESS: 'lozenge-progress',
  COMPLETED: 'lozenge-done',
};

function todayIso() {
  return new Date().toISOString().slice(0, 10);
}

export default function BoardView({
  project,
  tasks,
  members,
  selectedTaskId,
  conflictMsg,
  onClearConflict,
  onRefresh,
  onOpenCreateTask,
  onSelectTask,
  onMoveStatus,
}) {
  const [viewMode, setViewMode] = useState('board'); // 'board' | 'list'
  const [search, setSearch] = useState('');
  const [assigneeFilter, setAssigneeFilter] = useState('all'); // 'all' | 'unassigned' | userId
  const [dragTaskId, setDragTaskId] = useState(null);
  const [dragOverCol, setDragOverCol] = useState(null);

  const memberMap = useMemo(() => {
    const m = new Map();
    for (const mem of members) m.set(mem.user_id, mem);
    return m;
  }, [members]);

  const filteredTasks = useMemo(() => {
    const q = search.trim().toLowerCase();
    return tasks.filter((t) => {
      if (assigneeFilter === 'unassigned' && t.assignee_id != null) return false;
      if (assigneeFilter !== 'all' && assigneeFilter !== 'unassigned' && t.assignee_id !== Number(assigneeFilter)) {
        return false;
      }
      if (q) {
        const hay = `tf-${t.task_id} ${t.title} ${t.description || ''}`.toLowerCase();
        if (!hay.includes(q)) return false;
      }
      return true;
    });
  }, [tasks, search, assigneeFilter]);

  const grouped = useMemo(() => {
    const map = { NOT_STARTED: [], IN_PROGRESS: [], COMPLETED: [] };
    for (const t of filteredTasks) {
      if (map[t.status]) map[t.status].push(t);
      else map.NOT_STARTED.push(t);
    }
    return map;
  }, [filteredTasks]);

  const today = todayIso();

  function handleDrop(targetStatus) {
    setDragOverCol(null);
    if (dragTaskId == null) return;
    const task = tasks.find((t) => t.task_id === dragTaskId);
    setDragTaskId(null);
    if (!task || task.status === targetStatus) return;
    onMoveStatus(task, targetStatus);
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
          <h1 className="page-title">Board</h1>
          <div className="toolbar-group">
            <button type="button" className="btn btn-secondary btn-sm" onClick={onRefresh}>
              <RefreshCw size={15} /> Refresh
            </button>
            <button type="button" className="btn btn-primary btn-sm" onClick={onOpenCreateTask}>
              <Plus size={16} /> Create issue
            </button>
          </div>
        </div>

        <div className="toolbar">
          <div className="toolbar-group">
            <div className="search-box">
              <Search size={16} />
              <input
                className="input input-sm"
                placeholder="Search board..."
                value={search}
                onChange={(e) => setSearch(e.target.value)}
              />
            </div>

            <select
              className="select select-sm"
              style={{ width: 200 }}
              value={assigneeFilter}
              onChange={(e) => setAssigneeFilter(e.target.value)}
            >
              <option value="all">All assignees</option>
              <option value="unassigned">Unassigned</option>
              {members.map((m) => (
                <option key={m.user_id} value={String(m.user_id)}>
                  {m.username} (#{m.user_id})
                </option>
              ))}
            </select>
          </div>

          <div className="segmented">
            <button type="button" className={viewMode === 'board' ? 'active' : ''} onClick={() => setViewMode('board')}>
              <Kanban size={13} /> Board
            </button>
            <button type="button" className={viewMode === 'list' ? 'active' : ''} onClick={() => setViewMode('list')}>
              <List size={13} /> List
            </button>
          </div>
        </div>
      </div>

      <div className="page-content">
        {conflictMsg && (
          <div className="banner banner-warn">
            <div style={{ display: 'flex', alignItems: 'center', gap: 8 }}>
              <AlertTriangle size={16} />
              <span>{conflictMsg}</span>
            </div>
            <div style={{ display: 'flex', gap: 6 }}>
              <button
                type="button"
                className="btn btn-secondary btn-sm"
                onClick={() => {
                  onClearConflict();
                  onRefresh();
                }}
              >
                Reload tasks
              </button>
              <button type="button" className="btn btn-subtle btn-sm" onClick={onClearConflict}>
                Dismiss
              </button>
            </div>
          </div>
        )}

        {viewMode === 'board' ? (
          <div className="board-grid">
            {TASK_STATUSES.map((col, colIdx) => {
              const items = grouped[col.id] || [];
              const prevCol = colIdx > 0 ? TASK_STATUSES[colIdx - 1] : null;
              const nextCol = colIdx < TASK_STATUSES.length - 1 ? TASK_STATUSES[colIdx + 1] : null;

              return (
                <div
                  key={col.id}
                  className={`board-column ${dragOverCol === col.id ? 'drag-over' : ''}`}
                  onDragOver={(e) => {
                    e.preventDefault();
                    if (dragOverCol !== col.id) setDragOverCol(col.id);
                  }}
                  onDragLeave={() => {
                    if (dragOverCol === col.id) setDragOverCol(null);
                  }}
                  onDrop={(e) => {
                    e.preventDefault();
                    handleDrop(col.id);
                  }}
                >
                  <div className="column-header">
                    <span className="column-title">
                      <span>{col.short}</span>
                      <span className="column-count">{items.length}</span>
                    </span>
                  </div>

                  {items.length === 0 ? (
                    <div
                      style={{
                        padding: '18px 8px',
                        textAlign: 'center',
                        fontSize: 12,
                        color: 'var(--ink-muted)',
                        border: '1px dashed var(--border-strong)',
                        borderRadius: 'var(--radius-sm)',
                      }}
                    >
                      Drop issues here
                    </div>
                  ) : (
                    items.map((task) => {
                      const assignee = task.assignee_id ? memberMap.get(task.assignee_id) : null;
                      const tone = assignee ? avatarTone(assignee.user_id) : null;
                      const overdue = task.due_date && task.status !== 'COMPLETED' && task.due_date < today;

                      return (
                        <article
                          key={task.task_id}
                          draggable
                          onDragStart={() => setDragTaskId(task.task_id)}
                          onDragEnd={() => {
                            setDragTaskId(null);
                            setDragOverCol(null);
                          }}
                          className={`task-card ${selectedTaskId === task.task_id ? 'selected' : ''}`}
                          onClick={() => onSelectTask(task.task_id)}
                        >
                          <div className="task-card-title">{task.title}</div>

                          <div className="task-card-meta">
                            <div className="task-card-left">
                              <span className="task-key">TF-{task.task_id}</span>
                              <span className="version-pill">v{task.version}</span>
                              {task.due_date && (
                                <span className={`date-chip ${overdue ? 'overdue' : ''}`}>
                                  <Calendar size={10} />
                                  {task.due_date}
                                </span>
                              )}
                            </div>

                            <div style={{ display: 'flex', alignItems: 'center', gap: 6 }}>
                              <div className="card-move-row" onClick={(e) => e.stopPropagation()}>
                                {prevCol && (
                                  <button
                                    type="button"
                                    className="card-move-btn"
                                    title={`Move to ${prevCol.label}`}
                                    onClick={() => onMoveStatus(task, prevCol.id)}
                                  >
                                    <ArrowLeft size={11} />
                                  </button>
                                )}
                                {nextCol && (
                                  <button
                                    type="button"
                                    className="card-move-btn"
                                    title={`Move to ${nextCol.label}`}
                                    onClick={() => onMoveStatus(task, nextCol.id)}
                                  >
                                    <ArrowRight size={11} />
                                  </button>
                                )}
                              </div>

                              {assignee ? (
                                <span
                                  className="avatar"
                                  title={`Assigned to ${assignee.username}`}
                                  style={{ width: 30, height: 30, fontSize: 12, background: tone.bg, color: tone.fg }}
                                >
                                  {initialsOf(assignee.username)}
                                </span>
                              ) : (
                                <span
                                  className="avatar"
                                  title="Unassigned"
                                  style={{
                                    width: 30,
                                    height: 30,
                                    fontSize: 12,
                                    background: 'var(--bg-subtle)',
                                    color: 'var(--ink-muted)',
                                  }}
                                >
                                  —
                                </span>
                              )}
                            </div>
                          </div>
                        </article>
                      );
                    })
                  )}
                </div>
              );
            })}
          </div>
        ) : (
          <div className="table-wrap">
            <table className="data-table">
              <thead>
                <tr>
                  <th style={{ width: 90 }}>Key</th>
                  <th>Summary</th>
                  <th style={{ width: 130 }}>Status</th>
                  <th style={{ width: 150 }}>Assignee</th>
                  <th style={{ width: 110 }}>Start</th>
                  <th style={{ width: 110 }}>Due</th>
                  <th style={{ width: 70 }}>Ver</th>
                </tr>
              </thead>
              <tbody>
                {filteredTasks.length === 0 ? (
                  <tr>
                    <td colSpan={7} style={{ textAlign: 'center', padding: 28, color: 'var(--ink-muted)' }}>
                      No issues found.
                    </td>
                  </tr>
                ) : (
                  filteredTasks.map((t) => {
                    const assignee = t.assignee_id ? memberMap.get(t.assignee_id) : null;
                    return (
                      <tr key={t.task_id} className="clickable" onClick={() => onSelectTask(t.task_id)}>
                        <td className="mono" style={{ fontWeight: 600, color: 'var(--blue)' }}>
                          TF-{t.task_id}
                        </td>
                        <td style={{ fontWeight: 500 }}>{t.title}</td>
                        <td>
                          <span className={`lozenge ${STATUS_LOZENGE[t.status] || 'lozenge-todo'}`}>
                            {statusMeta(t.status).short}
                          </span>
                        </td>
                        <td>{assignee ? assignee.username : <span style={{ color: 'var(--ink-muted)' }}>Unassigned</span>}</td>
                        <td className="mono" style={{ fontSize: 12, color: 'var(--ink-muted)' }}>
                          {t.start_date || '—'}
                        </td>
                        <td className="mono" style={{ fontSize: 12, color: 'var(--ink-muted)' }}>
                          {t.due_date || '—'}
                        </td>
                        <td className="mono" style={{ fontSize: 12, color: 'var(--ink-muted)' }}>
                          v{t.version}
                        </td>
                      </tr>
                    );
                  })
                )}
              </tbody>
            </table>
          </div>
        )}
      </div>
    </div>
  );
}
