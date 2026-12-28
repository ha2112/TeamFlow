import React, { useMemo } from 'react';
import { CalendarRange, Plus, RefreshCw } from 'lucide-react';
import { statusMeta } from '../lib/protocol';

const BAR_CLASS = {
  NOT_STARTED: 'gantt-bar-todo',
  IN_PROGRESS: 'gantt-bar-progress',
  IN_REVIEW: 'gantt-bar-review',
  PASSED: 'gantt-bar-passed',
  COMPLETED: 'gantt-bar-done',
};

function parseDay(str) {
  if (!str) return null;
  const [y, m, d] = str.split('-').map(Number);
  if (!y || !m || !d) return null;
  return Date.UTC(y, m - 1, d);
}

function dayIso(ms) {
  return new Date(ms).toISOString().slice(0, 10);
}

const DAY_MS = 86_400_000;

export default function GanttView({ project, tasks, onRefresh, onOpenCreateTask, onSelectTask }) {
  const timeline = useMemo(() => {
    const dated = tasks
      .map((t) => {
        const s = parseDay(t.start_date) ?? parseDay(t.due_date);
        const e = parseDay(t.due_date) ?? parseDay(t.start_date);
        return { task: t, startMs: s, endMs: e };
      });

    const valid = dated.filter((d) => d.startMs != null && d.endMs != null);
    const nowUtc = parseDay(new Date().toISOString().slice(0, 10));

    let minMs = valid.length ? Math.min(...valid.map((d) => d.startMs)) : nowUtc;
    let maxMs = valid.length ? Math.max(...valid.map((d) => d.endMs)) : nowUtc + 13 * DAY_MS;

    // Pad 1 day before and after, enforce minimum 10-day window.
    minMs -= DAY_MS;
    maxMs += DAY_MS;
    const spanDays = Math.max(10, Math.round((maxMs - minMs) / DAY_MS) + 1);
    const totalDays = Math.min(spanDays, 90);
    const days = [];
    for (let i = 0; i < totalDays; i++) {
      const ms = minMs + i * DAY_MS;
      days.push({ ms, iso: dayIso(ms), label: dayIso(ms).slice(5) });
    }
    return { rows: dated, minMs, totalDays, days, todayIso: dayIso(nowUtc) };
  }, [tasks]);

  return (
    <div style={{ display: 'flex', flexDirection: 'column', height: '100%' }}>
      <div className="page-header">
        <div className="breadcrumb">
          <span>Projects</span>
          <span>/</span>
          <span>{project.name}</span>
        </div>
        <div className="page-title-row">
          <h1 className="page-title">Timeline (Gantt)</h1>
          <div className="toolbar-group">
            <span className="lozenge lozenge-todo">To Do</span>
            <span className="lozenge lozenge-progress">In Progress</span>
            <span className="lozenge lozenge-review">Review</span>
            <span className="lozenge lozenge-passed">Passed</span>
            <span className="lozenge lozenge-done">Done</span>
            <button type="button" className="btn btn-secondary btn-sm" onClick={onRefresh}>
              <RefreshCw size={15} /> Refresh
            </button>
            <button type="button" className="btn btn-primary btn-sm" onClick={onOpenCreateTask}>
              <Plus size={16} /> Create issue
            </button>
          </div>
        </div>
      </div>

      <div className="page-content">
        {tasks.length === 0 ? (
          <div className="empty-state">
            <CalendarRange size={34} color="var(--ink-muted)" />
            <h3>No tasks to schedule yet</h3>
            <p>Create issues with start and due dates to visualize your project timeline here.</p>
          </div>
        ) : (
          <div className="gantt-shell">
            <div className="gantt-grid">
              <div className="gantt-header">
                <div className="gantt-header-label">Issue</div>
                <div
                  className="gantt-days"
                  style={{ gridTemplateColumns: `repeat(${timeline.totalDays}, minmax(52px, 1fr))` }}
                >
                  {timeline.days.map((d) => (
                    <div key={d.iso} className={`gantt-day-cell ${d.iso === timeline.todayIso ? 'today' : ''}`}>
                      {d.label}
                    </div>
                  ))}
                </div>
              </div>

              {timeline.rows.map(({ task, startMs, endMs }) => {
                let leftPct = 0;
                let widthPct = 0;
                const hasRange = startMs != null && endMs != null;
                if (hasRange) {
                  const startIdx = Math.max(0, Math.round((startMs - timeline.minMs) / DAY_MS));
                  const endIdx = Math.min(timeline.totalDays - 1, Math.round((endMs - timeline.minMs) / DAY_MS));
                  const len = Math.max(1, endIdx - startIdx + 1);
                  leftPct = (startIdx / timeline.totalDays) * 100;
                  widthPct = (len / timeline.totalDays) * 100;
                }

                return (
                  <div key={task.task_id} className="gantt-row">
                    <div className="gantt-task-cell" onClick={() => onSelectTask(task.task_id)}>
                      <span className="task-key">TF-{task.task_id}</span>
                      <span className="gantt-task-title" title={task.title}>
                        {task.title}
                      </span>
                    </div>

                    <div className="gantt-track">
                      {hasRange ? (
                        <div
                          className={`gantt-bar ${BAR_CLASS[task.status] || 'gantt-bar-todo'}`}
                          style={{ left: `${leftPct}%`, width: `${widthPct}%` }}
                          title={`${task.title} (${task.start_date || task.due_date} → ${task.due_date || task.start_date}) · ${statusMeta(task.status).label}`}
                          onClick={() => onSelectTask(task.task_id)}
                        >
                          {task.start_date || task.due_date} → {task.due_date || task.start_date}
                        </div>
                      ) : (
                        <span className="gantt-unscheduled" onClick={() => onSelectTask(task.task_id)}>
                          No dates set — click to schedule
                        </span>
                      )}
                    </div>
                  </div>
                );
              })}
            </div>
          </div>
        )}
      </div>
    </div>
  );
}
