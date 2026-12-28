// Separate-socket file upload & download engine.
// Each transfer opens its own dedicated WebSocket (/ws) -> bridge opens a fresh
// separate TCP/TLS file socket to TeamFlow server, keeping the main socket unblocked.

import { TF_CHUNK_RAW_MAX, TF_FILE_MAX, base64ToBytes, bytesToBase64, utf8ByteLength, uuidv4 } from './protocol';
import { sha256Hex } from './sha256';
import { TeamFlowError } from './teamflowClient';

class FileSocketSession {
  constructor(mainClient, label) {
    this.mainClient = mainClient;
    this.label = label;
    this.ws = null;
    this.nextId = 1;
    this.pending = new Map();
    this.eventHandlers = new Set();
    this.reqTypes = new Map();
  }

  connect() {
    return new Promise((resolve, reject) => {
      this.mainClient.addLog({
        socket: this.label,
        dir: 'INFO',
        message: `Opening separate file socket to ${this.mainClient.wsUrl}`,
      });
      const ws = new WebSocket(this.mainClient.wsUrl);
      this.ws = ws;

      ws.onopen = () => {
        this.mainClient.addLog({
          socket: this.label,
          dir: 'INFO',
          message: 'Separate file socket connected',
        });
        resolve();
      };

      ws.onerror = () => {
        reject(new TeamFlowError('FILE_SOCKET_ERROR', 'Failed to open separate file socket'));
      };

      ws.onmessage = (ev) => {
        const raw = typeof ev.data === 'string' ? ev.data : '';
        let parsed = null;
        try {
          parsed = JSON.parse(raw);
        } catch {
          // ignore
        }
        this.mainClient.addLog({
          socket: this.label,
          dir: 'RECV',
          len: utf8ByteLength(raw),
          raw,
          parsed,
        });

        if (!parsed || typeof parsed !== 'object') return;
        if (parsed.kind === 'RES') {
          const entry = this.pending.get(parsed.id);
          if (entry) {
            this.pending.delete(parsed.id);
            if (parsed.status === 'OK') entry.resolve(parsed.data || {});
            else entry.reject(new TeamFlowError(parsed.error?.code || 'ERROR', parsed.error?.message || 'Transfer error', parsed));
          }
        } else if (parsed.kind === 'EVENT') {
          for (const fn of this.eventHandlers) {
            try {
              fn(parsed);
            } catch {
              // ignore
            }
          }
        }
      };

      ws.onclose = () => {
        for (const [, entry] of this.pending) {
          entry.reject(new TeamFlowError('FILE_SOCKET_CLOSED', 'File socket closed'));
        }
        this.pending.clear();
        this.mainClient.addLog({
          socket: this.label,
          dir: 'INFO',
          message: 'Separate file socket closed',
        });
      };
    });
  }

  onEvent(fn) {
    this.eventHandlers.add(fn);
    return () => this.eventHandlers.delete(fn);
  }

  request(type, data) {
    if (!this.ws || this.ws.readyState !== WebSocket.OPEN) {
      return Promise.reject(new TeamFlowError('FILE_SOCKET_CLOSED', 'File socket is not open'));
    }
    const id = this.nextId++;
    const frame = { kind: 'REQ', id, type, data };
    const raw = JSON.stringify(frame);
    this.reqTypes.set(id, type);
    this.mainClient.addLog({
      socket: this.label,
      dir: 'SEND',
      len: utf8ByteLength(raw),
      raw,
      parsed: frame,
    });
    return new Promise((resolve, reject) => {
      this.pending.set(id, { resolve, reject });
      this.ws.send(raw);
    });
  }

  close() {
    if (this.ws) {
      try {
        this.ws.close(1000, 'transfer done');
      } catch {
        // ignore
      }
      this.ws = null;
    }
  }
}

export async function uploadFileToTask(mainClient, taskId, file, { onProgress, signal } = {}) {
  if (file.size > TF_FILE_MAX) {
    throw new TeamFlowError('FILE_TOO_LARGE', `File exceeds 10 MiB limit (${file.size} bytes)`);
  }

  const report = (state) => {
    if (onProgress) onProgress(state);
  };

  report({ phase: 'hashing', sent: 0, total: file.size, percent: 0 });
  const rawBytes = new Uint8Array(await file.arrayBuffer());
  const localHash = await sha256Hex(rawBytes);

  report({ phase: 'requesting', sent: 0, total: file.size, percent: 2 });
  const grant = await mainClient.request('UPLOAD_FILE', {
    task_id: taskId,
    file_name: file.name,
    size: file.size,
  });

  const { upload_id: uploadId, transfer_token: token, chunk_size: chunkSize = TF_CHUNK_RAW_MAX } = grant;
  const label = mainClient.allocateFileSocketLabel();
  const fsock = new FileSocketSession(mainClient, label);

  try {
    await fsock.connect();
    await fsock.request('BIND_TRANSFER', {
      upload_id: uploadId,
      transfer_token: token,
    });

    let offset = 0;
    let index = 0;
    while (offset < rawBytes.length) {
      if (signal?.aborted) {
        try {
          await fsock.request('CANCEL_UPLOAD', { upload_id: uploadId });
        } catch {
          // ignore
        }
        throw new TeamFlowError('CANCELLED', 'Upload cancelled by user');
      }

      const end = Math.min(offset + chunkSize, rawBytes.length);
      const slice = rawBytes.subarray(offset, end);
      await fsock.request('FILE_CHUNK', {
        upload_id: uploadId,
        index,
        content_b64: bytesToBase64(slice),
      });
      offset = end;
      index += 1;
      const pct = rawBytes.length === 0 ? 95 : Math.min(96, Math.round((offset / rawBytes.length) * 95));
      report({ phase: 'uploading', sent: offset, total: rawBytes.length, percent: pct, socket: label });
    }

    if (signal?.aborted) {
      try {
        await fsock.request('CANCEL_UPLOAD', { upload_id: uploadId });
      } catch {
        // ignore
      }
      throw new TeamFlowError('CANCELLED', 'Upload cancelled by user');
    }

    report({ phase: 'finalizing', sent: rawBytes.length, total: rawBytes.length, percent: 98, socket: label });
    const done = await fsock.request('FINISH_UPLOAD', {
      upload_id: uploadId,
      operation_id: uuidv4(),
    });

    if (done.hash && done.hash !== localHash) {
      throw new TeamFlowError('HASH_MISMATCH', `SHA-256 mismatch (local ${localHash.slice(0, 12)}, server ${done.hash.slice(0, 12)})`);
    }

    report({ phase: 'done', sent: rawBytes.length, total: rawBytes.length, percent: 100, socket: label });
    return {
      file_id: done.file_id,
      task_id: taskId,
      name: file.name,
      size_bytes: file.size,
      hash: done.hash || localHash,
      created_at: new Date().toISOString(),
    };
  } finally {
    fsock.close();
  }
}

export async function downloadFileFromServer(mainClient, fileMeta, { onProgress } = {}) {
  const report = (state) => {
    if (onProgress) onProgress(state);
  };

  report({ phase: 'requesting', received: 0, total: fileMeta.size_bytes || 0, percent: 0 });
  const grant = await mainClient.request('DOWNLOAD_FILE', { file_id: fileMeta.file_id });
  const { download_id: downloadId, token, name, size, hash: expectedHash } = grant;

  const label = mainClient.allocateFileSocketLabel();
  const fsock = new FileSocketSession(mainClient, label);

  try {
    await fsock.connect();
    await fsock.request('BIND_DOWNLOAD', {
      download_id: downloadId,
      token,
    });

    const chunks = [];
    let receivedBytes = 0;
    let expectedIndex = 0;

    const streamDone = new Promise((resolve, reject) => {
      fsock.onEvent((ev) => {
        if (ev.type === 'FILE_CHUNK') {
          const d = ev.data || {};
          if (d.download_id !== downloadId) return;
          if (d.index !== expectedIndex) {
            reject(new TeamFlowError('INVALID_CHUNK', `Out-of-order chunk ${d.index} (expected ${expectedIndex})`));
            return;
          }
          const bytes = base64ToBytes(d.content_b64 || '');
          chunks.push(bytes);
          receivedBytes += bytes.length;
          expectedIndex += 1;
          const pct = size > 0 ? Math.min(98, Math.round((receivedBytes / size) * 98)) : 98;
          report({ phase: 'downloading', received: receivedBytes, total: size, percent: pct, socket: label });
        } else if (ev.type === 'DOWNLOAD_COMPLETE') {
          if (ev.data?.download_id === downloadId) {
            resolve(ev.data);
          }
        } else if (ev.type === 'TRANSFER_FAILED') {
          const err = ev.data?.error;
          reject(new TeamFlowError(err?.code || 'TRANSFER_FAILED', err?.message || 'Download failed'));
        }
      });
    });

    await fsock.request('READ_FILE', { download_id: downloadId, offset: 0 });
    const complete = await streamDone;

    const merged = new Uint8Array(receivedBytes);
    let pos = 0;
    for (const c of chunks) {
      merged.set(c, pos);
      pos += c.length;
    }

    report({ phase: 'verifying', received: receivedBytes, total: size, percent: 99, socket: label });
    const actualHash = await sha256Hex(merged);
    const wantHash = complete?.hash || expectedHash;
    if (wantHash && actualHash !== wantHash) {
      throw new TeamFlowError('HASH_MISMATCH', `Downloaded file hash mismatch (${actualHash.slice(0, 12)} != ${wantHash.slice(0, 12)})`);
    }

    const blob = new Blob([merged], { type: 'application/octet-stream' });
    const url = URL.createObjectURL(blob);
    const a = document.createElement('a');
    a.href = url;
    a.download = name || fileMeta.name || `file-${fileMeta.file_id}`;
    document.body.appendChild(a);
    a.click();
    a.remove();
    setTimeout(() => URL.revokeObjectURL(url), 10_000);

    report({ phase: 'done', received: receivedBytes, total: size, percent: 100, socket: label, verifiedHash: actualHash });
    return { name, size: receivedBytes, hash: actualHash };
  } finally {
    fsock.close();
  }
}
