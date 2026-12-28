import React, { useEffect, useMemo, useRef, useState } from 'react';
import { ChevronDown, ChevronUp, Copy, Download, Search, Terminal, Trash2, X } from 'lucide-react';

const LARGE_PREVIEW_THRESHOLD = 420;

const CALL_TYPES = new Set([
  'CREATE_CALL',
  'JOIN_CALL',
  'LEAVE_CALL',
  'END_CALL',
  'GET_ACTIVE_CALL',
  'RTC_DESCRIPTION',
  'ICE_CANDIDATE',
  'CALL_STARTED',
  'PARTICIPANT_JOINED',
  'PARTICIPANT_LEFT',
  'CALL_ENDED',
  'CALL_ERROR',
]);

export default function ProtocolLogDrawer({ logs, onClear, onClose }) {
  const [filter, setFilter] = useState('all'); // 'all' | 'main' | 'file' | 'events' | 'errors' | 'calls'
  const [query, setQuery] = useState('');
  const [expanded, setExpanded] = useState(() => new Set());
  const [tall, setTall] = useState(false);
  const [autoScroll, setAutoScroll] = useState(true);
  const listRef = useRef(null);

  const filtered = useMemo(() => {
    const q = query.trim().toLowerCase();
    return logs.filter((entry) => {
      if (filter === 'main' && entry.socket !== 'MAIN') return false;
      if (filter === 'file' && !entry.socket.startsWith('FILE')) return false;
      if (filter === 'events' && entry.parsed?.kind !== 'EVENT') return false;
      if (filter === 'errors' && !entry.isError) return false;
      if (filter === 'calls' && !CALL_TYPES.has(entry.frameType)) return false;
      if (q) {
        const hay = `${entry.socket} ${entry.dir} ${entry.frameType} ${entry.summary} ${entry.raw}`.toLowerCase();
        if (!hay.includes(q)) return false;
      }
      return true;
    });
  }, [logs, filter, query]);

  useEffect(() => {
    if (autoScroll && listRef.current) {
      listRef.current.scrollTop = listRef.current.scrollHeight;
    }
  }, [filtered.length, autoScroll]);

  function toggleExpand(seq) {
    setExpanded((prev) => {
      const next = new Set(prev);
      if (next.has(seq)) next.delete(seq);
      else next.add(seq);
      return next;
    });
  }

  function copyRaw(text) {
    if (navigator.clipboard) {
      navigator.clipboard.writeText(text).catch(() => {});
    }
  }

  function exportLogFile() {
    const lines = logs.map((e) => {
      if (e.raw) {
        return `${e.ts} [${e.dir} ${e.socket} len=${e.len}] ${e.raw}`;
      }
      return `${e.ts} [${e.dir} ${e.socket}] ${e.summary}`;
    });
    const blob = new Blob([lines.join('\n') + '\n'], { type: 'text/plain;charset=utf-8' });
    const url = URL.createObjectURL(blob);
    const a = document.createElement('a');
    a.href = url;
    a.download = `teamflow-client-${new Date().toISOString().replace(/[:.]/g, '-')}.log`;
    document.body.appendChild(a);
    a.click();
    a.remove();
    setTimeout(() => URL.revokeObjectURL(url), 5000);
  }

  const pills = [
    { id: 'all', label: 'All' },
    { id: 'main', label: 'Main' },
    { id: 'file', label: 'File Socket' },
    { id: 'events', label: 'Events' },
    { id: 'calls', label: 'Calls' },
    { id: 'errors', label: 'Errors' },
  ];

  return (
    <section className="log-dock" style={{ height: tall ? 400 : 230 }}>
      <div className="log-dock-head">
        <div className="log-dock-title">
          <Terminal size={14} color="var(--blue)" />
          <span>Protocol Wire Log (M1/M2 Exact Frames)</span>
          <span className="mono" style={{ fontWeight: 500, color: 'var(--ink-muted)' }}>
            {filtered.length}/{logs.length}
          </span>
        </div>

        <div className="log-filters">
          {pills.map((p) => (
            <button
              key={p.id}
              type="button"
              className={`filter-pill ${filter === p.id ? 'active' : ''}`}
              onClick={() => setFilter(p.id)}
            >
              {p.label}
            </button>
          ))}

          <div className="search-box" style={{ width: 170 }}>
            <Search size={12} />
            <input
              className="input input-sm"
              style={{ height: 24, fontSize: 12, paddingLeft: 26 }}
              placeholder="Filter type or JSON..."
              value={query}
              onChange={(e) => setQuery(e.target.value)}
            />
          </div>

          <label style={{ display: 'inline-flex', alignItems: 'center', gap: 4, fontSize: 11, color: 'var(--ink-secondary)' }}>
            <input type="checkbox" checked={autoScroll} onChange={(e) => setAutoScroll(e.target.checked)} />
            Auto-scroll
          </label>

          <button type="button" className="btn btn-subtle btn-sm" style={{ height: 24 }} onClick={exportLogFile} title="Export .log file">
            <Download size={12} /> Export
          </button>

          <button type="button" className="btn btn-subtle btn-sm" style={{ height: 24 }} onClick={onClear} title="Clear log">
            <Trash2 size={12} />
          </button>

          <button type="button" className="btn btn-subtle btn-sm" style={{ height: 24 }} onClick={() => setTall((v) => !v)} title="Resize console">
            {tall ? <ChevronDown size={13} /> : <ChevronUp size={13} />}
          </button>

          <button type="button" className="btn btn-subtle btn-sm" style={{ height: 24 }} onClick={onClose} title="Close console">
            <X size={13} />
          </button>
        </div>
      </div>

      <div className="log-entries" ref={listRef}>
        {filtered.length === 0 ? (
          <div style={{ padding: 18, color: 'var(--ink-muted)', textAlign: 'center' }}>
            No protocol frames match the current filter.
          </div>
        ) : (
          filtered.map((entry) => {
            const isLarge = entry.raw && entry.raw.length > LARGE_PREVIEW_THRESHOLD;
            const isOpen = expanded.has(entry.seq);
            const displayRaw =
              isLarge && !isOpen
                ? `${entry.raw.slice(0, LARGE_PREVIEW_THRESHOLD)}…`
                : entry.raw;
            const shortTs = entry.ts.slice(11, 23);
            const dirLabel = entry.raw ? `[${entry.dir} len=${entry.len}]` : `[${entry.dir}]`;

            return (
              <div key={entry.seq} className={`log-row ${entry.isError ? 'is-error' : ''}`}>
                <span className="log-ts">{shortTs}</span>
                <span className={`log-sock ${entry.socket.startsWith('FILE') ? 'file' : ''}`}>
                  {entry.socket}
                </span>
                <span className={`log-dir ${entry.dir}`}>{dirLabel}</span>
                <span className="log-payload">
                  {entry.raw ? (
                    <>
                      <span>{displayRaw}</span>
                      {isLarge && (
                        <button type="button" className="log-inline-btn" onClick={() => toggleExpand(entry.seq)}>
                          {isOpen ? 'Collapse' : `Show raw (${entry.len} B)`}
                        </button>
                      )}
                      <button
                        type="button"
                        className="log-inline-btn"
                        onClick={() => copyRaw(entry.raw)}
                        title="Copy unaltered wire JSON"
                      >
                        <Copy size={9} style={{ verticalAlign: 'middle' }} />
                      </button>
                    </>
                  ) : (
                    <span style={{ color: 'var(--ink-secondary)' }}>{entry.summary}</span>
                  )}
                </span>
              </div>
            );
          })
        )}
      </div>
    </section>
  );
}
