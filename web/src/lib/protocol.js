// TeamFlow protocol constants and formatting helpers.

export const TASK_STATUSES = [
  { id: 'NOT_STARTED', label: 'To Do', short: 'TO DO', tone: 'todo' },
  { id: 'IN_PROGRESS', label: 'In Progress', short: 'IN PROGRESS', tone: 'progress' },
  { id: 'IN_REVIEW', label: 'Review', short: 'REVIEW', tone: 'review' },
  { id: 'PASSED', label: 'Passed', short: 'PASSED', tone: 'passed' },
  { id: 'COMPLETED', label: 'Done', short: 'DONE', tone: 'done' },
];

export const TF_FILE_MAX = 10 * 1024 * 1024;
export const TF_CHUNK_RAW_MAX = 32 * 1024;

const utf8Encoder = new TextEncoder();

export function utf8ByteLength(str) {
  return utf8Encoder.encode(str).length;
}

export function formatBytes(bytes) {
  if (bytes == null) return '0 B';
  if (bytes < 1024) return `${bytes} B`;
  if (bytes < 1024 * 1024) return `${(bytes / 1024).toFixed(1)} KB`;
  return `${(bytes / (1024 * 1024)).toFixed(2)} MB`;
}

export function formatUtcTime(iso) {
  if (!iso) return '';
  try {
    const d = new Date(iso);
    if (Number.isNaN(d.getTime())) return iso;
    return d.toLocaleTimeString([], { hour: '2-digit', minute: '2-digit', second: '2-digit' });
  } catch {
    return iso;
  }
}

export function formatShortDate(iso) {
  if (!iso) return '';
  try {
    const d = new Date(iso);
    if (Number.isNaN(d.getTime())) return iso;
    return d.toLocaleString([], {
      month: 'short',
      day: 'numeric',
      hour: '2-digit',
      minute: '2-digit',
    });
  } catch {
    return iso;
  }
}

export function utcNowMs() {
  const d = new Date();
  return d.toISOString();
}

export function initialsOf(name) {
  if (!name) return '?';
  const parts = String(name).trim().split(/[\s._-]+/).filter(Boolean);
  if (parts.length === 1) return parts[0].slice(0, 2).toUpperCase();
  return (parts[0][0] + parts[1][0]).toUpperCase();
}

const AVATAR_TONES = [
  { bg: '#0052CC', fg: '#FFFFFF' },
  { bg: '#0065FF', fg: '#FFFFFF' },
  { bg: '#008DA6', fg: '#FFFFFF' },
  { bg: '#00875A', fg: '#FFFFFF' },
  { bg: '#403294', fg: '#FFFFFF' },
  { bg: '#172B4D', fg: '#FFFFFF' },
];

export function avatarTone(seed) {
  const n = Number(seed) || String(seed || '').split('').reduce((acc, ch) => acc + ch.charCodeAt(0), 0);
  return AVATAR_TONES[Math.abs(n) % AVATAR_TONES.length];
}

export function statusMeta(status) {
  return TASK_STATUSES.find((s) => s.id === status) || TASK_STATUSES[0];
}

export function defaultWsUrl() {
  const proto = window.location.protocol === 'https:' ? 'wss:' : 'ws:';
  return `${proto}//${window.location.host}/ws`;
}

export function bytesToBase64(bytes) {
  let bin = '';
  const chunk = 0x8000;
  for (let i = 0; i < bytes.length; i += chunk) {
    bin += String.fromCharCode.apply(null, bytes.subarray(i, i + chunk));
  }
  return btoa(bin);
}

export function base64ToBytes(b64) {
  const bin = atob(b64);
  const out = new Uint8Array(bin.length);
  for (let i = 0; i < bin.length; i++) {
    out[i] = bin.charCodeAt(i);
  }
  return out;
}
