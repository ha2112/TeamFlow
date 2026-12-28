import React from 'react';
import {
  CalendarRange,
  Kanban,
  Mail,
  MessageSquare,
  Plus,
  Users,
  Video,
} from 'lucide-react';
import { initialsOf } from '../lib/protocol';

export default function Sidebar({
  projects,
  activeProjectId,
  activeView,
  unreadChat,
  unreadDm,
  hasActiveCall,
  wsUrl,
  onSelectProject,
  onSelectView,
  onOpenCreateProject,
}) {
  const hasProject = activeProjectId != null;

  const navItems = [
    { id: 'board', label: 'Board', icon: Kanban, needsProject: true },
    { id: 'gantt', label: 'Timeline', icon: CalendarRange, needsProject: true },
    { id: 'chat', label: 'Group Chat', icon: MessageSquare, needsProject: true, badge: unreadChat },
    { id: 'dm', label: 'Direct Messages', icon: Mail, needsProject: false, badge: unreadDm },
    { id: 'call', label: 'Video Call', icon: Video, needsProject: true, live: hasActiveCall },
    { id: 'members', label: 'Members', icon: Users, needsProject: true },
  ];

  return (
    <aside className="sidebar">
      <div className="sidebar-section">
        <div className="sidebar-header-row">
          <span className="sidebar-label">Projects</span>
          <button
            type="button"
            className="btn btn-subtle btn-sm"
            style={{ height: 24, padding: '0 6px' }}
            onClick={onOpenCreateProject}
            title="Create project"
          >
            <Plus size={13} /> New
          </button>
        </div>

        {projects.length === 0 ? (
          <div style={{ fontSize: 12, color: 'var(--ink-muted)', padding: '6px 2px' }}>
            No projects yet. Create one or accept an invitation.
          </div>
        ) : (
          <div className="project-list">
            {projects.map((p) => {
              const active = p.project_id === activeProjectId;
              return (
                <button
                  key={p.project_id}
                  type="button"
                  className={`project-item ${active ? 'active' : ''}`}
                  onClick={() => onSelectProject(p.project_id)}
                >
                  <span className="project-square">{initialsOf(p.name)}</span>
                  <span className="project-item-name" title={p.name}>
                    {p.name}
                  </span>
                  {p.member_role === 'OWNER' && (
                    <span className="lozenge lozenge-owner" style={{ height: 16, fontSize: 9 }}>
                      OWN
                    </span>
                  )}
                </button>
              );
            })}
          </div>
        )}
      </div>

      <nav className="sidebar-nav">
        <div className="sidebar-label" style={{ padding: '4px 10px 6px' }}>
          Workspace
        </div>
        {navItems.map((item) => {
          const Icon = item.icon;
          const disabled = item.needsProject && !hasProject;
          return (
            <button
              key={item.id}
              type="button"
              disabled={disabled}
              className={`nav-item ${activeView === item.id ? 'active' : ''}`}
              onClick={() => onSelectView(item.id)}
            >
              <Icon size={16} />
              <span>{item.label}</span>
              {item.live && <span className="nav-badge nav-badge-live">LIVE</span>}
              {!item.live && item.badge > 0 && <span className="nav-badge">{item.badge}</span>}
            </button>
          );
        })}
      </nav>

      <div className="sidebar-footer">
        <span style={{ fontWeight: 600, color: 'var(--ink-secondary)' }}>Wire Bridge</span>
        <span className="mono" style={{ overflow: 'hidden', textOverflow: 'ellipsis', whiteSpace: 'nowrap' }}>
          {wsUrl}
        </span>
      </div>
    </aside>
  );
}
