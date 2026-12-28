import React, { useMemo, useState } from 'react';
import {
  AlertTriangle,
  Calendar,
  CheckCircle2,
  CheckSquare,
  ChevronDown,
  ChevronRight,
  Flag,
  Layers,
  Plus,
  RefreshCw,
  Search,
  X,
} from 'lucide-react';
import { TASK_STATUSES, avatarTone, initialsOf, statusMeta } from '../lib/protocol';

function todayIso() {
  return new Date().toISOString().slice(0, 10);
}

function CompleteSprintModal({ sprint, doneCount, carryCount, onClose, onConfirm }) {
  const [busy, setBusy] = useState(false);

  async function submit() {
    setBusy(true);
    try {
      await onConfirm();
      onClose();
    } finally {
      setBusy(false);
    }
  }

  return (
    <div className="modal-backdrop" onClick={onClose}>
      <div className="modal-card" onClick={(e) => e.stopPropagation()}>
        <div className="modal-head">
          <div style={{ display: 'flex', alignItems: 'center', gap: 10 }}>
            <Flag size={18} color="var(--blue)" />
            <h3>Complete {sprint.name}</h3>
          </div>
          <button type="button" className="btn btn-subtle btn-xs" onClick={onClose}>
            <X size={16} />
          </button>
        </div>

        <div className="modal-body">
          <p style={{ margin: 0, color: 'var(--ink-secondary)', fontSize: 14.5 }}>
            Completing <strong>{sprint.name}</strong> will start{' '}
            <strong>Sprint {sprint.sprint_num + 1}</strong> for everyone in this project:
          </p>

          <div className="sprint-summary-box">
            <div className="sprint-summary-row">
              <span className="lozenge lozenge-done">{doneCount} Done</span>
              <span>
                Stay archived in <strong>{sprint.name}</strong> and will <strong>not</strong> appear in Sprint{' '}
                {sprint.sprint_num + 1}.
              </span>
            </div>
            <div className="sprint-summary-row">
              <span className="lozenge lozenge-progress">{carryCount} Open</span>
              <span>
                Unfinished issues (To Do / In Progress / Review / Passed) automatically move to{' '}
                <strong>Sprint {sprint.sprint_num + 1}</strong>.
              </span>
            </div>
          </div>
        </div>

        <div className="modal-foot">
          <button type="button" className="btn btn-secondary" onClick={onClose} disabled={busy}>
            Cancel
          </button>
          <button type="button" className="btn btn-primary" onClick={submit} disabled={busy}>
            <CheckCircle2 size={16} />
            {busy ? 'Completing...' : `Complete ${sprint.name}`}
          </button>
        </div>
      </div>
    </div>
  );
}

export default function BoardView({
  project,
  tasks,
  sprints,
  activeSprintNum,
  members,
  selectedTaskId,
  conflictMsg,
  onClearConflict,
  onRefresh,
  onOpenCreateTask,
  onSelectTask,
  onMoveStatus,
  onCompleteSprint,
}) {
  const [search, setSearch] = useState('');
  const [statusFilter, setStatusFilter] = useState('all');
  const [assigneeFilter, setAssigneeFilter] = useState('all');
  const [collapsed, setCollapsed] = useState(() => new Set());
  const [showCompleted, setShowCompleted] = useState(true);
  const [confirmSprint, setConfirmSprint] = useState(null);
  const [updatingTaskId, setUpdatingTaskId] = useState(null);

  const memberMap = useMemo(() => {
    const m = new Map();
    for (const mem of members) m.set(mem.user_id, mem);
    return m;
  }, [members]);

  const filteredTasks = useMemo(() => {
    const q = search.trim().toLowerCase();
    return tasks.filter((t) => {
      if (statusFilter !== 'all' && t.status !== statusFilter) return false;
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
  }, [tasks, search, statusFilter, assigneeFilter]);

  const sprintList = useMemo(() => {
    const list =
      Array.isArray(sprints) && sprints.length > 0
        ? sprints
        : [{ sprint_num: activeSprintNum || 1, name: `Sprint ${activeSprintNum || 1}`, status: 'ACTIVE' }];
    return [...list].sort((a, b) => {
      if (a.status === 'ACTIVE' && b.status !== 'ACTIVE') return -1;
      if (b.status === 'ACTIVE' && a.status !== 'ACTIVE') return 1;
      return b.sprint_num - a.sprint_num;
    });
  }, [sprints, activeSprintNum]);

  const tasksBySprint = useMemo(() => {
    const map = new Map();
    for (const s of sprintList) map.set(s.sprint_num, []);
    for (const t of filteredTasks) {
      const snum = t.sprint_num || activeSprintNum || 1;
      if (!map.has(snum)) map.set(snum, []);
      map.get(snum).push(t);
    }
    return map;
  }, [filteredTasks, sprintList, activeSprintNum]);

  const allTasksBySprint = useMemo(() => {
    const map = new Map();
    for (const t of tasks) {
      const snum = t.sprint_num || activeSprintNum || 1;
      if (!map.has(snum)) map.set(snum, []);
      map.get(snum).push(t);
    }
    return map;
  }, [tasks, activeSprintNum]);

  const completedSprintsCount = sprintList.filter((s) => s.status === 'COMPLETED').length;
  const visibleSprints = sprintList.filter((s) => s.status === 'ACTIVE' || showCompleted);
  const today = todayIso();

  function toggleCollapse(sprintNum) {
    setCollapsed((prev) => {
      const next = new Set(prev);
      if (next.has(sprintNum)) next.delete(sprintNum);
      else next.add(sprintNum);
      return next;
    });
  }

  async function handleInlineStatusChange(task, nextStatus) {
    if (task.status === nextStatus) return;
    setUpdatingTaskId(task.task_id);
    try {
      await onMoveStatus(task, nextStatus);
    } finally {
      setUpdatingTaskId(null);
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
          <div style={{ display: 'flex', alignItems: 'center', gap: 12 }}>
            <h1 className="page-title">Sprints</h1>
            <span className="lozenge lozenge-progress">Active: Sprint {activeSprintNum || 1}</span>
          </div>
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
                placeholder="Search issues..."
                value={search}
                onChange={(e) => setSearch(e.target.value)}
              />
            </div>

            <select
              className="select select-sm"
              style={{ width: 175 }}
              value={statusFilter}
              onChange={(e) => setStatusFilter(e.target.value)}
            >
              <option value="all">All statuses</option>
              {TASK_STATUSES.map((s) => (
                <option key={s.id} value={s.id}>
                  {s.label}
                </option>
              ))}
            </select>

            <select
              className="select select-sm"
              style={{ width: 195 }}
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

          {completedSprintsCount > 0 && (
            <label
              style={{
                display: 'inline-flex',
                alignItems: 'center',
                gap: 8,
                fontSize: 13.5,
                color: 'var(--ink-secondary)',
                cursor: 'pointer',
              }}
            >
              <input
                type="checkbox"
                checked={showCompleted}
                onChange={(e) => setShowCompleted(e.target.checked)}
              />
              Show completed sprints ({completedSprintsCount})
            </label>
          )}
        </div>
      </div>

      <div className="page-content">
        {conflictMsg && (
          <div className="banner banner-warn">
            <div style={{ display: 'flex', alignItems: 'center', gap: 10 }}>
              <AlertTriangle size={18} />
              <span>{conflictMsg}</span>
            </div>
            <div style={{ display: 'flex', gap: 8 }}>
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

        <div className="sprint-stack">
          {visibleSprints.map((sprint) => {
            const isActive = sprint.status === 'ACTIVE';
            const isCollapsed = collapsed.has(sprint.sprint_num);
            const items = tasksBySprint.get(sprint.sprint_num) || [];
            const rawItems = allTasksBySprint.get(sprint.sprint_num) || [];
            const doneTotal = rawItems.filter((t) => t.status === 'COMPLETED').length;
            const openTotal = rawItems.length - doneTotal;

            return (
              <section key={sprint.sprint_num} className={`sprint-card ${isActive ? 'active' : 'completed'}`}>
                <div className="sprint-header" onClick={() => toggleCollapse(sprint.sprint_num)}>
                  <div className="sprint-header-left">
                    <span className="sprint-chevron">
                      {isCollapsed ? <ChevronRight size={18} /> : <ChevronDown size={18} />}
                    </span>
                    <Layers size={17} color={isActive ? 'var(--blue)' : 'var(--ink-muted)'} />
                    <span className="sprint-name">{sprint.name}</span>
                    <span className={`lozenge ${isActive ? 'lozenge-progress' : 'lozenge-done'}`}>
                      {isActive ? 'ACTIVE' : 'COMPLETED'}
                    </span>
                    <span className="sprint-count">
                      {items.length} {items.length === 1 ? 'issue' : 'issues'}
                    </span>
                  </div>

                  <div className="sprint-header-right" onClick={(e) => e.stopPropagation()}>
                    <div className="sprint-stat-pills" title="Status breakdown in this sprint">
                      {TASK_STATUSES.map((st) => {
                        const c = rawItems.filter((t) => t.status === st.id).length;
                        if (c === 0) return null;
                        return (
                          <span key={st.id} className={`lozenge lozenge-${st.tone}`} style={{ height: 22, fontSize: 11 }}>
                            {c} {st.label}
                          </span>
                        );
                      })}
                    </div>

                    {isActive && (
                      <button
                        type="button"
                        className="btn btn-secondary btn-sm"
                        onClick={() =>
                          setConfirmSprint({
                            sprint,
                            doneCount: doneTotal,
                            carryCount: openTotal,
                          })
                        }
                      >
                        <Flag size={14} /> Complete sprint
                      </button>
                    )}
                  </div>
                </div>

                {!isCollapsed && (
                  <div className="sprint-body">
                    {items.length === 0 ? (
                      <div className="sprint-empty">
                        {isActive ? (
                          <>
                            <span>No issues in {sprint.name} yet.</span>
                            <button type="button" className="btn btn-subtle btn-xs" onClick={onOpenCreateTask}>
                              <Plus size={14} /> Create issue
                            </button>
                          </>
                        ) : (
                          <span>No archived issues in {sprint.name}.</span>
                        )}
                      </div>
                    ) : (
                      <div className="issue-list">
                        {items.map((task) => {
                          const assignee = task.assignee_id ? memberMap.get(task.assignee_id) : null;
                          const tone = assignee ? avatarTone(assignee.user_id) : null;
                          const overdue = task.due_date && task.status !== 'COMPLETED' && task.due_date < today;
                          const st = statusMeta(task.status);
                          const isSelected = selectedTaskId === task.task_id;
                          const isDone = task.status === 'COMPLETED';

                          return (
                            <div
                              key={task.task_id}
                              role="button"
                              tabIndex={0}
                              className={`issue-row ${isSelected ? 'selected' : ''} ${isDone ? 'is-done' : ''}`}
                              onClick={() => onSelectTask(task.task_id)}
                              onKeyDown={(e) => {
                                if (e.key === 'Enter' || e.key === ' ') {
                                  e.preventDefault();
                                  onSelectTask(task.task_id);
                                }
                              }}
                            >
                              <div className="issue-row-main">
                                <span className="issue-type-icon" title="Task">
                                  <CheckSquare size={16} color="var(--blue)" />
                                </span>
                                <span className="issue-key">TF-{task.task_id}</span>
                                <span className="issue-title" title={task.title}>
                                  {task.title}
                                </span>
                                {task.due_date && (
                                  <span className={`date-chip ${overdue ? 'overdue' : ''}`}>
                                    <Calendar size={12} />
                                    {task.due_date}
                                  </span>
                                )}
                                <span className="version-pill">v{task.version}</span>
                              </div>

                              <div className="issue-row-right" onClick={(e) => e.stopPropagation()}>
                                <select
                                  aria-label={`Status for TF-${task.task_id}`}
                                  className={`status-select status-tone-${st.tone}`}
                                  value={task.status}
                                  disabled={updatingTaskId === task.task_id}
                                  onChange={(e) => handleInlineStatusChange(task, e.target.value)}
                                >
                                  {TASK_STATUSES.map((opt) => (
                                    <option key={opt.id} value={opt.id}>
                                      {opt.short}
                                    </option>
                                  ))}
                                </select>

                                <div className="issue-assignee" title={assignee ? `Assigned to ${assignee.username}` : 'Unassigned'}>
                                  {assignee ? (
                                    <>
                                      <span
                                        className="avatar"
                                        style={{ width: 30, height: 30, fontSize: 12, background: tone.bg, color: tone.fg }}
                                      >
                                        {initialsOf(assignee.username)}
                                      </span>
                                      <span className="issue-assignee-name">{assignee.username}</span>
                                    </>
                                  ) : (
                                    <>
                                      <span
                                        className="avatar"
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
                                      <span className="issue-assignee-name muted">Unassigned</span>
                                    </>
                                  )}
                                </div>
                              </div>
                            </div>
                          );
                        })}
                      </div>
                    )}
                  </div>
                )}
              </section>
            );
          })}
        </div>
      </div>

      {confirmSprint && (
        <CompleteSprintModal
          sprint={confirmSprint.sprint}
          doneCount={confirmSprint.doneCount}
          carryCount={confirmSprint.carryCount}
          onClose={() => setConfirmSprint(null)}
          onConfirm={onCompleteSprint}
        />
      )}
    </div>
  );
}
